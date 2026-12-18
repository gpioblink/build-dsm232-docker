// SPDX-License-Identifier: GPL-2.0-only
/* Real misc_open, VFS file lifetime and request_firmware with SDK blobs.
 * Only MMIO backing, stop/power operations and explicit fault injection are
 * synthetic. No audio firmware executes and no playback success is emulated.
 */
#include <kunit/test.h>
#include <linux/file.h>
#include <linux/firmware.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/iopoll.h>
#include <linux/limits.h>
#include <linux/major.h>
#include <linux/miscdevice.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>

#include "cnc-audio-board-config.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "../../drivers/celestial/audio/audio_reg_def.h"
#include "../../drivers/celestial/audio/cnc1800_audio.h"

static struct platform_device *audio_pdev;
static const struct firmware *audio_text_fw, *audio_data_fw, *audio_ext_fw;
static volatile unsigned char *cnc_audio_reg_base, *audmcu_base;
static unsigned int *audio_handshake_addr;
static unsigned int requests, releases, resets, stops, power_calls, io_writes;
static const char *failed_name, *resized_name;
static size_t resized_bytes;
static bool io_busy;

static int test_request_firmware(const struct firmware **firmware,
				 const char *name, struct device *device)
{
	int ret;

	requests++;
	if (failed_name && !strcmp(name, failed_name))
		return -ENOENT;
	ret = request_firmware(firmware, name, device);
	/* Alter only this returned object's public length for invalid-size
	 * injection; the underlying firmware-loader allocation is unchanged.
	 */
	if (!ret && resized_name && !strcmp(name, resized_name))
		((struct firmware *)*firmware)->size = resized_bytes;
	return ret;
}

static void test_release_firmware(const struct firmware *firmware)
{
	if (firmware)
		releases++;
	release_firmware(firmware);
}

static u32 test_audio_readl(unsigned int address)
{
	u32 value = readl(cnc_audio_reg_base + (address & 0xfffff));

	if (address == CSM1800_RISC_IO_PROT && io_busy)
		value |= 0x100;
	return value;
}

static void test_audio_writel(unsigned int address, u32 value)
{
	io_writes++;
	if (address == CSM1800_AUDIO_RISC_CTRL && value == BIT(25))
		resets++;
	writel(value, cnc_audio_reg_base + (address & 0xfffff));
}

static void cnc_audio_send_stop_cmd(int channel) { stops++; }
static void power_audio_on(int mode) { power_calls++; }

#define request_firmware test_request_firmware
#define release_firmware test_release_firmware
#define audio_readl(address) test_audio_readl(address)
#define audio_writel(address,value) test_audio_writel(address,value)
#include "cnc-audio-slice.h"
#undef request_firmware
#undef release_firmware

static const struct file_operations test_audio_fops = {
	.owner = THIS_MODULE,
	.open = cnc_audio_open,
	.release = cnc_audio_release,
};
static struct miscdevice test_audio_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "cnc_audio_kunit",
	.fops = &test_audio_fops,
};

struct audio_handle { struct file *file; };

static void close_audio(void *argument)
{
	struct audio_handle *handle = argument;
	struct file *file = handle->file;

	if (!file)
		return;
	handle->file = NULL;
	filp_close(file, NULL);
	/* KUnit is a kthread: complete deferred release before checking users. */
	flush_delayed_fput();
}

static struct file *open_audio_raw(void)
{
	struct file *file;

	scoped_with_init_fs()
		file = filp_open("/dev/cnc_audio_kunit", O_RDWR, 0);
	return file;
}

static struct audio_handle *manage_file(struct kunit *test, struct file *file)
{
	struct audio_handle *handle;

	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR(file), "audio open: %ld", PTR_ERR(file));
	handle = kunit_kzalloc(test, sizeof(*handle), GFP_KERNEL);
	if (!handle) {
		filp_close(file, NULL);
		flush_delayed_fput();
		KUNIT_FAIL(test, "No handle memory");
		return NULL;
	}
	handle->file = file;
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, close_audio, handle), 0);
	return handle;
}

static int create_node(void)
{
	struct path parent;
	struct dentry *child;
	int ret;

	child = start_creating_path(AT_FDCWD, "/dev/cnc_audio_kunit", &parent, 0);
	if (IS_ERR(child))
		return PTR_ERR(child);
	ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
		S_IFCHR | 0600, MKDEV(MISC_MAJOR, test_audio_misc.minor), NULL);
	end_creating_path(&parent, child);
	return ret;
}

static int media_suite_init(struct kunit_suite *suite)
{
	int ret;

	wait_for_initramfs();
	cnc_audio_reg_base = vzalloc(CSM_AUDIO_REG_SIZE);
	audmcu_base = vzalloc(AUDIO_STUFF_SIZE);
	if (!cnc_audio_reg_base || !audmcu_base) {
		ret = -ENOMEM;
		goto free_memory;
	}
	audio_pdev = platform_device_register_simple("cnc-audio-kunit", 0, NULL, 0);
	if (IS_ERR(audio_pdev)) {
		ret = PTR_ERR(audio_pdev);
		goto free_memory;
	}
	ret = misc_register(&test_audio_misc);
	if (ret)
		goto unregister_platform;
	scoped_with_init_fs()
		ret = create_node();
	if (!ret)
		return 0;
	misc_deregister(&test_audio_misc);
unregister_platform:
	platform_device_unregister(audio_pdev);
free_memory:
	vfree((void *)cnc_audio_reg_base);
	vfree((void *)audmcu_base);
	return ret;
}

static void media_suite_exit(struct kunit_suite *suite)
{
	misc_deregister(&test_audio_misc);
	platform_device_unregister(audio_pdev);
	vfree((void *)cnc_audio_reg_base);
	vfree((void *)audmcu_base);
}

static int media_init(struct kunit *test)
{
#ifdef CNC_AUDIO_READY_GATED
	audio_ready=true;
#endif
	if (process_num || audio_text_fw || audio_data_fw || audio_ext_fw)
		return -EBUSY;
	memset((void *)cnc_audio_reg_base, 0, CSM_AUDIO_REG_SIZE);
	memset((void *)(cnc_audio_reg_base + 0x10000), 0xa5, 0x20000);
	memset((void *)audmcu_base, 0xa5, AUDIO_STUFF_SIZE);
	requests = releases = resets = stops = power_calls = io_writes = 0;
	failed_name = resized_name = NULL;
	resized_bytes = 0;
	io_busy = false;
	return 0;
}

static void misc_open_preserves_descriptor_and_loads_firmware(struct kunit *test)
{
	int minor = test_audio_misc.minor;
	struct audio_handle *handle = manage_file(test, open_audio_raw());

	KUNIT_EXPECT_PTR_EQ(test, handle->file->private_data, &test_audio_misc);
	KUNIT_EXPECT_EQ(test, test_audio_misc.minor, minor);
	KUNIT_EXPECT_EQ(test, process_num, 1U);
	KUNIT_EXPECT_EQ(test, requests, 3U);
	KUNIT_EXPECT_EQ(test, resets, 1U);
	close_audio(handle);
	KUNIT_EXPECT_EQ(test, process_num, 0U);
	KUNIT_EXPECT_EQ(test, releases, 3U);
	KUNIT_EXPECT_EQ(test, stops, 2U);
	KUNIT_EXPECT_EQ(test, test_audio_misc.minor, minor);
}

static void independent_opens_and_duplicate_share_firmware(struct kunit *test)
{
	struct audio_handle *first = manage_file(test, open_audio_raw());
	struct audio_handle *duplicate = manage_file(test, get_file(first->file));
	struct audio_handle *second = manage_file(test, open_audio_raw());
	struct audio_handle *again;

	KUNIT_EXPECT_EQ(test, process_num, 2U);
	KUNIT_EXPECT_EQ(test, requests, 3U);
	close_audio(first);
	KUNIT_EXPECT_EQ(test, process_num, 2U);
	close_audio(duplicate);
	KUNIT_EXPECT_EQ(test, process_num, 1U);
	KUNIT_EXPECT_EQ(test, releases, 0U);
	close_audio(second);
	KUNIT_EXPECT_EQ(test, process_num, 0U);
	KUNIT_EXPECT_EQ(test, releases, 3U);
	again = manage_file(test, open_audio_raw());
	KUNIT_EXPECT_EQ(test, requests, 6U);
	KUNIT_EXPECT_EQ(test, resets, 3U); /* first start, last close, next start */
	close_audio(again);
}

static void uploaded_words_match_original_firmware_bytes(struct kunit *test)
{
	struct audio_handle *handle = manage_file(test, open_audio_raw());

	KUNIT_EXPECT_MEMEQ(test, (void *)(cnc_audio_reg_base + (CSM1800_AUD_ICACHE_BASE & 0xfffff)), audio_text_fw->data, 0x8000);
	KUNIT_EXPECT_MEMEQ(test, (void *)(audmcu_base + AUDIO_INS_OFFSET), audio_text_fw->data, audio_text_fw->size);
	KUNIT_EXPECT_MEMEQ(test, (void *)(cnc_audio_reg_base + (CSM1800_AUD_DSRAM_BASE & 0xfffff)), audio_data_fw->data, audio_data_fw->size);
	KUNIT_EXPECT_MEMEQ(test, (void *)(audmcu_base + AUDIO_DATA_OFFSET), audio_ext_fw->data, audio_ext_fw->size);
	KUNIT_EXPECT_EQ(test, readl(cnc_audio_reg_base + (CSM1800_AUD_ICACHE_BASE & 0xfffff) + 0x8000), 0xa5a5a5a5U);
	KUNIT_EXPECT_EQ(test, readl(cnc_audio_reg_base + (CSM1800_AUD_DSRAM_BASE & 0xfffff) + audio_data_fw->size), 0xa5a5a5a5U);
	KUNIT_EXPECT_EQ(test, readl(audmcu_base + AUDIO_INS_OFFSET + audio_text_fw->size), 0xa5a5a5a5U);
	KUNIT_EXPECT_EQ(test, readl(audmcu_base + AUDIO_DATA_OFFSET + audio_ext_fw->size), 0xa5a5a5a5U);
	KUNIT_EXPECT_EQ(test, audio_readl(CSM1800_AUD_MAILBOX5), (u32)AUDIO_DATA_REGION);
	close_audio(handle);
}

static void missing_firmware_unwinds_and_can_retry(struct kunit *test)
{
	static const char * const names[] = { "audio_fw_text.bin", "audio_fw_data.bin", "audio_fw_ext_data.bin" };
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		struct file *file;
		struct audio_handle *handle;

		failed_name = names[i];
		requests = releases = io_writes = 0;
		file = open_audio_raw();
		KUNIT_ASSERT_TRUE(test, IS_ERR(file));
		KUNIT_EXPECT_EQ(test, PTR_ERR(file), (long)-ENOENT);
		KUNIT_EXPECT_EQ(test, process_num, 0U);
		KUNIT_EXPECT_EQ(test, releases, i);
		KUNIT_EXPECT_EQ(test, io_writes, 0U);
		KUNIT_EXPECT_PTR_EQ(test, audio_text_fw, NULL);
		KUNIT_EXPECT_PTR_EQ(test, audio_data_fw, NULL);
		KUNIT_EXPECT_PTR_EQ(test, audio_ext_fw, NULL);
		failed_name = NULL;
		handle = manage_file(test, open_audio_raw());
		close_audio(handle);
	}
}

static void invalid_sizes_are_rejected_before_io(struct kunit *test)
{
	static const struct { const char *name; size_t bytes; unsigned int loaded; } invalid[] = {
		{ "audio_fw_text.bin", 0, 1 }, { "audio_fw_text.bin", 0x7ffc, 1 },
		{ "audio_fw_text.bin", AUDIO_INS_SIZE + 4, 1 }, { "audio_fw_text.bin", 0x8001, 1 },
		{ "audio_fw_data.bin", 0, 2 }, { "audio_fw_data.bin", AUDIO_DSRAM_WINDOW_SIZE + 4, 2 },
		{ "audio_fw_data.bin", 3, 2 }, { "audio_fw_ext_data.bin", 0, 3 },
		{ "audio_fw_ext_data.bin", AUDIO_DATA_SIZE + 4, 3 }, { "audio_fw_ext_data.bin", 3, 3 },
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(invalid); i++) {
		struct file *file;

		resized_name = invalid[i].name;
		resized_bytes = invalid[i].bytes;
		requests = releases = io_writes = 0;
		file = open_audio_raw();
		KUNIT_ASSERT_TRUE(test, IS_ERR(file));
		KUNIT_EXPECT_EQ(test, PTR_ERR(file), (long)-EINVAL);
		KUNIT_EXPECT_EQ(test, process_num, 0U);
		KUNIT_EXPECT_EQ(test, releases, invalid[i].loaded);
		KUNIT_EXPECT_EQ(test, io_writes, 0U);
		KUNIT_EXPECT_PTR_EQ(test, audio_text_fw, NULL);
		KUNIT_EXPECT_PTR_EQ(test, audio_data_fw, NULL);
		KUNIT_EXPECT_PTR_EQ(test, audio_ext_fw, NULL);
	}
}

static void stuck_io_times_out_without_reset_or_upload(struct kunit *test)
{
	struct file *file;
	struct audio_handle *handle;

	io_busy = true;
	file = open_audio_raw();
	KUNIT_ASSERT_TRUE(test, IS_ERR(file));
	KUNIT_EXPECT_EQ(test, PTR_ERR(file), (long)-ETIMEDOUT);
	KUNIT_EXPECT_EQ(test, process_num, 0U);
	KUNIT_EXPECT_EQ(test, releases, 3U);
	KUNIT_EXPECT_EQ(test, resets, 0U);
	KUNIT_EXPECT_EQ(test, readl(audmcu_base), 0xa5a5a5a5U);
	io_busy = false;
	handle = manage_file(test, open_audio_raw());
	close_audio(handle);
}

static void reference_overflow_does_not_touch_device(struct kunit *test)
{
	struct file *file;

	process_num = UINT_MAX;
	file = open_audio_raw();
	process_num = 0;
	KUNIT_ASSERT_TRUE(test, IS_ERR(file));
	KUNIT_EXPECT_EQ(test, PTR_ERR(file), (long)-EMFILE);
	KUNIT_EXPECT_EQ(test, requests, 0U);
	KUNIT_EXPECT_EQ(test, io_writes, 0U);
}

static struct kunit_case audio_cases[] = {
	KUNIT_CASE(misc_open_preserves_descriptor_and_loads_firmware),
	KUNIT_CASE(independent_opens_and_duplicate_share_firmware),
	KUNIT_CASE(uploaded_words_match_original_firmware_bytes),
	KUNIT_CASE(missing_firmware_unwinds_and_can_retry),
	KUNIT_CASE(invalid_sizes_are_rejected_before_io),
	KUNIT_CASE(stuck_io_times_out_without_reset_or_upload),
	KUNIT_CASE(reference_overflow_does_not_touch_device),
	{}
};
static struct kunit_suite media_suite = {
	.name = "cnc1800l-media-audio",
	.suite_init = media_suite_init,
	.suite_exit = media_suite_exit,
	.init = media_init,
	.test_cases = audio_cases,
};
kunit_test_suite(media_suite);
MODULE_LICENSE("GPL");
