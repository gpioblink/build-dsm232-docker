// SPDX-License-Identifier: GPL-2.0-only
/* Production filter control, mailbox and character frontend. Linux VFS,
 * usercopy, locks and file references are real; MCU registers/ACKs and the
 * reserved buffer are fixtures. SDK control bodies provide a separate reference.
 */
#include <kunit/test.h>
#include <linux/bitmap.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/firmware.h>
#include <linux/platform_device.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kthread.h>
#include <linux/lockdep.h>
#include <linux/mman.h>
#include <linux/mm.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/poll.h>
#include <linux/sched/mm.h>
#include <linux/sched/signal.h>
#include <linux/semaphore.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>

#define xport_mem_base filter_memory
#define xport_mips_transaction_begin filter_mips_begin
#define xport_mips_transaction_end filter_mips_end
#define xport_mips_write_locked filter_mips_write_locked
#define xport_mips_wait_idle_locked filter_mips_wait_idle
#define xport_mips_read_locked filter_mips_read_locked
#define xport_mips_read filter_mips_read
#define xport_mips_read_ex filter_mips_read_ex
#define xport_mips_write filter_mips_write
#include "cnc-audio-board-config.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "cnc-xport-header.h"
#include "../../drivers/celestial/xport/xport_dma1800.h"
#include "../../drivers/celestial/xport/xport_mips1800.h"
#include "cnc-xport-input-state.h"

void __iomem *filter_memory;
struct filter_command { u32 command, value, writing; };
struct filter_bank {
	u32 registers[0x1000 / 4], firmware[0x5000];
	struct filter_command commands[256];
	unsigned int posted, stalled, pointer_writes;
	bool pending, bad_access, publish_first, bad_publication;
	u32 first_frame_pending;
	bool lost_first_irq;
};
struct filter_context {
	struct filter_bank *ported, *sdk, *active;
	u8 *allocation, *memory;
	void __user *user;
	struct mm_struct *mm;
	unsigned int clears, hold_at;
	bool bad_clear, fail_allocation, bad_payload_access, hold_copy;
	struct completion copy_held, copy_release;
	u32 payload_accesses;
	u8 *payload_low, *payload_top;
	struct completion held, release;
};
static struct filter_context *model;
static const u8 section_bytes[] = { 0x42, 0xb0, 5, 0x12, 0x34, 0x56, 0x78, 0x9a };
static const unsigned int test_filters[] = { 0, 31, 32, 33, 36, 62 };
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma0_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma1_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma2_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma3_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq1_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(crc_wait_queue);
static wait_queue_head_t filter_wait_queue[MAX_FILTER_NUM];
static unsigned int crc_err_idx = 0xffff, last_crc_error_idx = -1;

static u32 filter_readl(int address)
{
	struct filter_bank *bank = model->active;
	u32 offset = (u32)address & 0xfffff;

	if (offset >= sizeof(bank->registers) || offset % 4) {
		bank->bad_access = true;
		return 0;
	}
	if ((u32)address == MIPS_CMD_REQ && bank->pending && bank->stalled != bank->posted) {
		struct filter_command *request = &bank->commands[bank->posted - 1];

		if (model->hold_at == bank->posted) {
			complete(&model->held);
			wait_for_completion(&model->release);
		}
		if (request->command >= ARRAY_SIZE(bank->firmware)) {
			bank->bad_access = true;
		} else if (request->writing) {
			u32 previous = bank->firmware[request->command];

			bank->firmware[request->command] = request->value;
			if ((request->command & 0xff) == 0x36)
				bank->firmware[request->command & ~0xff] &= ~BIT(31);
			if (bank->publish_first && !(request->command & 0xff) &&
			    !(previous & BIT(31)) && (request->value & BIT(31))) {
				unsigned int index = (request->command >> 8) - 16;

				if (index < MAX_FILTER_NUM) {
					u32 base = FLT_BUF_BASE_ADDR(index);

					if (bank->registers[(0x440 + index * 8) / 4] != base ||
					    bank->registers[(0x444 + index * 8) / 4] != base)
						bank->bad_publication = true;
					memcpy(model->memory + base - XPORT_MEM_BASE, section_bytes, sizeof(section_bytes));
					bank->registers[(0x440 + index * 8) / 4] = base + 4096;
					if (index < 32)
						bank->first_frame_pending |= BIT(index);
				}
			}
		} else {
			bank->registers[(MIPS_CMD_DATA & 0xfffff) / 4] = bank->firmware[request->command];
		}
		bank->registers[offset / 4] &= ~BIT(31);
		bank->pending = false;
	}
	return bank->registers[offset / 4];
}

static void filter_writel(int address, int value)
{
	struct filter_bank *bank = model->active;
	u32 offset = (u32)address & 0xfffff;

	if (offset >= sizeof(bank->registers) || offset % 4) {
		bank->bad_access = true;
		return;
	}
	bank->registers[offset / 4] = value;
	if ((u32)address == XPORT_INT_CLS_ADDR1) {
		if (bank->first_frame_pending & (u32)value)
			bank->lost_first_irq = true;
		bank->first_frame_pending &= ~(u32)value;
	}
	if (offset >= 0x440 && offset < 0x440 + MAX_FILTER_NUM * 8)
		bank->pointer_writes++;
	if ((u32)address == MIPS_CMD_REQ) {
		if (bank->posted == ARRAY_SIZE(bank->commands)) {
			bank->bad_access = true;
			return;
		}
		bank->commands[bank->posted++] = (struct filter_command) {
			.command = (u32)value & ~(BIT(31) | BIT(30)),
			.value = value & BIT(30) ? bank->registers[(MIPS_CMD_DATA & 0xfffff) / 4] : 0,
			.writing = !!(value & BIT(30)),
		};
		bank->pending = true;
	}
}

static void filter_memset_io(void __iomem *address, int value, size_t count)
{
	u8 *destination = (u8 *)address;
	bool matched = false;

	model->clears++;
	for (unsigned int index = 0; index < MAX_FILTER_NUM; index++) {
		if (destination != model->memory + get_filter_buf_base_addr(index) - XPORT_MEM_BASE)
			continue;
		matched = true;
		if (count != get_filter_buf_size(index) ||
		    (model->active->firmware[(16 + index) << 8] & BIT(31)))
			model->bad_clear = true;
	}
	if (!matched || destination < model->memory || destination + count > model->memory + XPORT_MEM_SIZE) {
		model->bad_clear = true;
		return;
	}
	memset_io(address, value, count);
}

static void *filter_allocate(size_t size, gfp_t flags)
{
	return model->fail_allocation ? NULL : kvmalloc(size, flags);
}
static bool filter_io_valid(const void __iomem *address, size_t size)
{
	unsigned long offset = (unsigned long)address - (unsigned long)model->memory;

	model->payload_accesses++;
	if (offset >= XPORT_MEM_SIZE || size > XPORT_MEM_SIZE - offset ||
	    (model->payload_top && ((u8 *)address < model->payload_low ||
	     (u8 *)address > model->payload_top || size > model->payload_top - (u8 *)address))) {
		model->bad_payload_access = true;
		return false;
	}
	return true;
}
static u32 filter_payload_readl(const void __iomem *address)
{
	return filter_io_valid(address, 4) ? readl(address) : 0;
}
static u8 filter_payload_readb(const void __iomem *address)
{
	return filter_io_valid(address, 1) ? readb(address) : 0;
}
static void filter_copy_fromio(void *to, const void __iomem *from, size_t size)
{
	if (filter_io_valid(from, size))
		memcpy_fromio(to, from, size);
}
static unsigned long filter_copy_to_user(void __user *to, const void *from, unsigned long bytes)
{
	if (READ_ONCE(model->hold_copy)) {
		complete(&model->copy_held);
		wait_for_completion(&model->copy_release);
	}
	return copy_to_user(to, from, bytes);
}
#define copy_to_user filter_copy_to_user
#undef kvmalloc
#undef readl
#undef readb
#define kvmalloc filter_allocate
#define readl filter_payload_readl
#define readb filter_payload_readb
#define memcpy_fromio filter_copy_fromio
#define xport_readl filter_readl
#define xport_writel filter_writel
#include "cnc-xport-mips-body.h"
#define memset_io filter_memset_io
#include "cnc-xport-filter-body.h"
#undef memset_io
#undef readl
#undef readb
#include "cnc-xport-filter-sdk.h"
#include "filter-payload-scenarios.h"

/* Other endpoint classes have dedicated suites; these stubs are never used
 * by the filter endpoint paths tested here.
 */
static int filter_dma_channel_get(unsigned int channel) { return -EOPNOTSUPP; }
static void filter_dma_channel_put(unsigned int channel) {}
static int filter_dma_control_idle(unsigned int channel) { return -EOPNOTSUPP; }
static int filter_dma_half_empty(unsigned int engine, unsigned int channel) { return -EOPNOTSUPP; }
static int filter_dma_reset(unsigned int engine) { return -EOPNOTSUPP; }
static int filter_dma_enable(unsigned int engine) { return -EOPNOTSUPP; }
static int xport_firmware_initialize(void) { return -EOPNOTSUPP; }
#define xport_dma_channel_get filter_dma_channel_get
#define xport_dma_channel_put filter_dma_channel_put
#define xport_dma_control_idle filter_dma_control_idle
#define xport_dma_half_empty_check filter_dma_half_empty
#define xport_dma_reset filter_dma_reset
#define xport_dma_enable filter_dma_enable
#include "cnc-xport-filter-frontend.h"
#undef kvmalloc
#undef memcpy_fromio
#undef copy_to_user

static long filter_ioctl(struct file *file, unsigned int command, unsigned long argument)
{
	return xport_ioctl(NULL, file, command, argument);
}
static const struct file_operations filter_fops = {
	.owner = THIS_MODULE, .open = xport_open, .release = xport_release,
	.read = xport_read, .poll = xport_poll, .unlocked_ioctl = filter_ioctl,
};

static int create_filter_node(unsigned int index)
{
	struct path parent;
	struct dentry *child;
	char name[64];
	int ret;

	snprintf(name, sizeof(name), "/dev/cnc_filter_kunit_%u", index);
	child = start_creating_path(AT_FDCWD, name, &parent, 0);
	if (IS_ERR(child))
		return PTR_ERR(child);
	ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
		S_IFCHR | 0600, MKDEV(XPORT_MAJOR, XPORT_MINOR_FT_BASE + index), NULL);
	end_creating_path(&parent, child);
	return ret;
}

static struct platform_device *filter_fixture_device;
static int filter_suite_init(struct kunit_suite *suite)
{
	int ret;

	wait_for_initramfs();
	ret = register_chrdev(XPORT_MAJOR, "cnc-filter-kunit", &filter_fops);
	if (ret < 0)
		return ret;
	for (unsigned int i = 0; i < ARRAY_SIZE(test_filters); i++) {
		scoped_with_init_fs()
			ret = create_filter_node(test_filters[i]);
		if (ret) {
			unregister_chrdev(XPORT_MAJOR, "cnc-filter-kunit");
			return ret;
		}
	}
	filter_fixture_device = platform_device_register_simple("cnc-filter-payload-kunit", -1, NULL, 0);
	if (IS_ERR(filter_fixture_device)) {
		unregister_chrdev(XPORT_MAJOR, "cnc-filter-kunit");
		return PTR_ERR(filter_fixture_device);
	}
	return 0;
}
static void filter_suite_exit(struct kunit_suite *suite)
{
	platform_device_unregister(filter_fixture_device);
	unregister_chrdev(XPORT_MAJOR, "cnc-filter-kunit");
}
static void free_filter_memory(void *memory) { vfree(memory); }

static int filter_case_init(struct kunit *test)
{
	unsigned long address;
	int ret;

	model = kunit_kzalloc(test, sizeof(*model), GFP_KERNEL);
	if (!model)
		return -ENOMEM;
	model->ported = kunit_kzalloc(test, sizeof(*model->ported), GFP_KERNEL);
	model->sdk = kunit_kzalloc(test, sizeof(*model->sdk), GFP_KERNEL);
	if (!model->ported || !model->sdk)
		return -ENOMEM;
	model->active = model->ported;
	model->allocation = vzalloc(XPORT_MEM_SIZE + PAGE_SIZE * 2);
	if (!model->allocation)
		return -ENOMEM;
	ret = kunit_add_action_or_reset(test, free_filter_memory, model->allocation);
	if (ret)
		return ret;
	memset(model->allocation, 0xa5, XPORT_MEM_SIZE + PAGE_SIZE * 2);
	model->memory = model->allocation + PAGE_SIZE;
	filter_memory = (void __iomem *)model->memory;
	for (unsigned int index = 0; index < MAX_FILTER_NUM; index++)
		init_waitqueue_head(&filter_wait_queue[index]);
	bitmap_zero(xport_filter_opened, MAX_FILTER_NUM);
	xport_fw_loaded = xport_fw_ready = true;
	memset(xport_input_faulted, 0, sizeof(xport_input_faulted));
	init_completion(&model->held);
	init_completion(&model->release);
	init_completion(&model->copy_held);
	init_completion(&model->copy_release);
	xport_filter_firmware_reset();
	address = kunit_vm_mmap(test, NULL, 0, 12288, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!address || IS_ERR_VALUE(address))
		return -ENOMEM;
	model->user = (void __user *)address;
	if (vm_munmap(address + 8192, 4096))
		return -ENOMEM;
	return 0;
}

struct filter_file { struct file *file; };
static void close_filter(void *argument)
{
	struct filter_file *handle = argument;

	model->active = model->ported;
	model->ported->stalled = 0;
	model->hold_at = 0;
	complete_all(&model->release);
	if (handle->file) {
		filp_close(handle->file, NULL);
		handle->file = NULL;
		flush_delayed_fput();
	}
}

static struct filter_file *open_filter(struct kunit *test, unsigned int index)
{
	struct filter_file *handle = kunit_kzalloc(test, sizeof(*handle), GFP_KERNEL);
	char name[64];
	int ret;

	if (!handle)
		return NULL;
	snprintf(name, sizeof(name), "/dev/cnc_filter_kunit_%u", index);
	scoped_with_init_fs()
		handle->file = filp_open(name, O_RDWR | O_NONBLOCK, 0);
	if (IS_ERR(handle->file)) {
		KUNIT_FAIL(test, "filter %u open: %ld", index, PTR_ERR(handle->file));
		handle->file = NULL;
		return NULL;
	}
	ret = kunit_add_action_or_reset(test, close_filter, handle);
	return ret ? NULL : handle;
}

static long filter_scalar(struct filter_file *handle, unsigned int command, u32 value)
{
	if (copy_to_user(model->user, &value, sizeof(value)))
		return -EFAULT;
	return handle->file->f_op->unlocked_ioctl(handle->file, command, (unsigned long)model->user);
}

static void buffer_geometry_uses_adjacent_boundaries_for_all_filters(struct kunit *test)
{
	for (unsigned int index = 0; index < MAX_FILTER_NUM; index++) {
		KUNIT_EXPECT_EQ(test, get_filter_buf_base_addr(index), (u32)FLT_BUF_BASE_ADDR(index));
		KUNIT_EXPECT_EQ(test, get_filter_buf_top_addr(index), (u32)FLT_BUF_BASE_ADDR(index + 1));
		KUNIT_EXPECT_EQ(test, get_filter_buf_size(index), get_filter_buf_top_addr(index) - get_filter_buf_base_addr(index));
	}
	if (BASE_DDR_ADDR == 0x8000000) {
		KUNIT_EXPECT_EQ(test, get_filter_buf_size(36), 0x10000U);
		KUNIT_EXPECT_EQ(test, sdk_get_filter_buf_size(36), 0x20000U);
	} else {
		KUNIT_EXPECT_EQ(test, get_filter_buf_size(36), sdk_get_filter_buf_size(36));
	}
	KUNIT_EXPECT_EQ(test, get_filter_buf_base_addr(MAX_FILTER_NUM), ~0U);
}

static void sdk_control_command_words_match_for_all_filters_and_types(struct kunit *test)
{
	u32 bytes[6] = { 0x01234567, 0x89abcdef, 0xfedcba98, 0x10203040, 0x55667788, 0xaabbccdd };
	spinlock_t file_lock;
	unsigned int comparisons = 0;

	spin_lock_init(&file_lock);
	for (unsigned int index = 0; index < MAX_FILTER_NUM; index++) {
		for (unsigned int type = 0; type <= FILTER_TYPE_ES; type++) {
			memset(model->ported, 0, sizeof(*model->ported));
			memset(model->sdk, 0, sizeof(*model->sdk));
			model->active = model->ported;
			xport_filter_firmware_reset();
			KUNIT_ASSERT_EQ(test, xport_filter_reset(index), 0);
			KUNIT_ASSERT_EQ(test, xport_filter_set_type(index, type), 0);
			KUNIT_ASSERT_EQ(test, xport_filter_set_pidx(index, 0x80001fff, 0), 0);
			KUNIT_ASSERT_EQ(test, xport_filter_set_filter(index, (u8 *)bytes, (u8 *)bytes + 12), 0);
			KUNIT_ASSERT_EQ(test, xport_filter_enable(index, &file_lock), 0);
			KUNIT_ASSERT_EQ(test, xport_filter_disable(index, &file_lock), 0);
			model->active = model->sdk;
			KUNIT_ASSERT_EQ(test, sdk_xport_filter_reset(index), 0);
			KUNIT_ASSERT_EQ(test, sdk_xport_filter_set_type(index, type), 0);
			KUNIT_ASSERT_EQ(test, sdk_xport_filter_set_pidx(index, 0x80001fff, 0), 0);
			KUNIT_ASSERT_EQ(test, sdk_xport_filter_set_filter(index, (u8 *)bytes, (u8 *)bytes + 12), 0);
			KUNIT_ASSERT_EQ(test, sdk_xport_filter_enable(index, &file_lock), 0);
			KUNIT_ASSERT_EQ(test, sdk_xport_filter_disable(index, &file_lock), 0);
			KUNIT_ASSERT_EQ(test, xport_mips_transaction_begin(), 0);
			xport_mips_wait_idle_locked();
			xport_mips_transaction_end();
			KUNIT_ASSERT_EQ(test, model->ported->posted, model->sdk->posted);
			KUNIT_EXPECT_MEMEQ(test, model->ported->commands, model->sdk->commands,
				model->ported->posted * sizeof(struct filter_command));
			KUNIT_EXPECT_FALSE(test, model->ported->bad_access || model->sdk->bad_access);
			comparisons++;
		}
	}
	model->active = model->ported;
	KUNIT_EXPECT_EQ(test, comparisons, 252U);
}

static void invalid_controls_do_not_touch_firmware(struct kunit *test)
{
	u8 mask[24] = {};
	spinlock_t lock;

	spin_lock_init(&lock);
	KUNIT_EXPECT_EQ(test, xport_filter_reset(63), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_set_type(0, FILTER_TYPE_NUKOWN), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_set_type(0, 4), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_set_pidx(0, 0, 1), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_set_pidx(62, 0, 12), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_set_filter(0, NULL, mask), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_config_crc(0, 2, 0, 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_config_crc(0, 1, 0, 64), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_notify_crc(0, 2), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_save_crc(0, 2), -EINVAL);
	KUNIT_EXPECT_EQ(test, model->ported->posted, 0U);
}

static void unaligned_masks_stop_at_each_timeout_and_can_be_retried(struct kunit *test)
{
	u8 bytes[25];
	const u32 expected[] = { 0x04030201, 0x08070605, 0x0c0b0a09, 0x100f0e0d, 0x14131211, 0x18171615 };

	for (unsigned int i = 0; i < sizeof(bytes); i++)
		bytes[i] = i;
	for (unsigned int failed = 1; failed <= 6; failed++) {
		memset(model->ported, 0, sizeof(*model->ported));
		model->ported->stalled = failed;
		KUNIT_EXPECT_EQ(test, xport_filter_set_filter(62, bytes + 1, bytes + 13), -ETIMEDOUT);
		KUNIT_EXPECT_EQ(test, model->ported->posted, failed);
		model->ported->stalled = 0;
		KUNIT_ASSERT_EQ(test, xport_filter_set_filter(62, bytes + 1, bytes + 13), 0);
		for (unsigned int word = 0; word < ARRAY_SIZE(expected); word++)
			KUNIT_EXPECT_EQ(test, model->ported->firmware[FLT_FLT0_ADDR(62) + word], expected[word]);
	}
}

static void reset_failure_never_publishes_new_pointers_and_retry_completes(struct kunit *test)
{
	u32 base = get_filter_buf_base_addr(0);

	for (unsigned int failed = 1; failed <= 3; failed++) {
		memset(model->ported, 0, sizeof(*model->ported));
		xport_filter_firmware_reset();
		filter_writel(FLT_BUF_WP_ADDR(0), base + 8192);
		filter_writel(FLT_BUF_RP_ADDR(0), base + 4096);
		model->ported->pointer_writes = 0;
		model->ported->stalled = failed;
		KUNIT_EXPECT_EQ(test, xport_filter_reset(0), -ETIMEDOUT);
		KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, 0U);
		KUNIT_EXPECT_EQ(test, get_xport_filter_wp(0), base + 8192);
		KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base + 4096);
		model->ported->stalled = 0;
		KUNIT_ASSERT_EQ(test, xport_filter_reset(0), 0);
		KUNIT_EXPECT_EQ(test, get_xport_filter_wp(0), base);
		KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base);
	}
}

static void vfs_enable_keeps_first_frame_and_read_preserves_it_on_copy_fault(struct kunit *test)
{
	struct filter_file *handle = open_filter(test, 0);
	u8 actual[sizeof(section_bytes)];
	u32 queried_size;
	u32 base = get_filter_buf_base_addr(0);
	loff_t position = 0;
	struct poll_wqueues table;

	KUNIT_ASSERT_NOT_NULL(test, handle);
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_SECTION), 0L);
	model->ported->publish_first = true;
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_ENABLE, 1), 0L);
	KUNIT_EXPECT_FALSE(test, model->ported->bad_publication);
	KUNIT_EXPECT_FALSE(test, model->ported->lost_first_irq);
	KUNIT_EXPECT_EQ(test, get_xport_filter_wp(0), base + 4096);
	KUNIT_EXPECT_EQ(test, xport_filter_check_section_number(0), 4096);
	KUNIT_ASSERT_EQ(test, filter_ioctl(handle->file, XPORT_FILTER_IOC_QUERY_SIZE, (unsigned long)model->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&queried_size, model->user, sizeof(queried_size)), 0UL);
	KUNIT_EXPECT_EQ(test, queried_size, (u32)sizeof(section_bytes));
	poll_initwait(&table);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->poll(handle->file, &table.pt), (__poll_t)(POLLIN | POLLRDNORM));
	poll_freewait(&table);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->read(handle->file, NULL, 0, &position), 0L);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->read(handle->file, (void __user *)1, sizeof(actual), &position), (ssize_t)-EFAULT);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base);
	KUNIT_ASSERT_EQ(test, handle->file->f_op->read(handle->file, model->user, sizeof(actual), &position), (ssize_t)sizeof(actual));
	KUNIT_ASSERT_EQ(test, copy_from_user(actual, model->user, sizeof(actual)), 0UL);
	KUNIT_EXPECT_MEMEQ(test, actual, section_bytes, sizeof(actual));
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base + 4096);
	KUNIT_EXPECT_FALSE(test, model->ported->lost_first_irq);
}

static void repeated_enable_and_late_ack_retry_preserve_unread_data(struct kunit *test)
{
	struct filter_file *handle = open_filter(test, 0);
	u32 base = get_filter_buf_base_addr(0);
	unsigned int writes;

	KUNIT_ASSERT_NOT_NULL(test, handle);
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_SECTION), 0L);
	model->ported->publish_first = true;
	model->ported->stalled = model->ported->posted + 2; /* Enable read succeeds, write ACK stalls. */
	KUNIT_EXPECT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_ENABLE, 1), (long)-ETIMEDOUT);
	model->ported->stalled = 0;
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_ENABLE, 1), 0L);
	KUNIT_EXPECT_EQ(test, get_xport_filter_wp(0), base + 4096);
	filter_writel(FLT_BUF_WP_ADDR(0), base + 8192);
	filter_writel(FLT_BUF_RP_ADDR(0), base + 4096);
	writes = model->ported->pointer_writes;
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_ENABLE, 1), 0L);
	KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, writes);
	KUNIT_EXPECT_EQ(test, get_xport_filter_wp(0), base + 8192);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base + 4096);
	KUNIT_EXPECT_FALSE(test, model->ported->lost_first_irq);
}

static void shared_high_filter_irq_survives_until_its_last_user_stops(struct kunit *test)
{
	struct filter_file *first = open_filter(test, 32), *second = open_filter(test, 33), *low = open_filter(test, 31);
	u32 preserved = XPORT_IRQ0_CRC_NOTIFY | BIT(4);

	KUNIT_ASSERT_NOT_NULL(test, first);
	KUNIT_ASSERT_NOT_NULL(test, second);
	KUNIT_ASSERT_NOT_NULL(test, low);
	filter_writel(XPORT_INT_ENB_ADDR0, preserved);
	filter_writel(XPORT_INT_ENB_ADDR1, BIT(4));
	KUNIT_ASSERT_EQ(test, filter_scalar(first, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_TS), 0L);
	KUNIT_ASSERT_EQ(test, filter_scalar(second, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_TS), 0L);
	KUNIT_ASSERT_EQ(test, filter_scalar(low, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_TS), 0L);
	KUNIT_ASSERT_EQ(test, filter_scalar(first, XPORT_FILTER_IOC_ENABLE, 1), 0L);
	KUNIT_ASSERT_EQ(test, filter_scalar(second, XPORT_FILTER_IOC_ENABLE, 1), 0L);
	KUNIT_ASSERT_EQ(test, filter_scalar(low, XPORT_FILTER_IOC_ENABLE, 1), 0L);
	KUNIT_EXPECT_EQ(test, filter_readl(XPORT_INT_ENB_ADDR1), (u32)(BIT(31) | BIT(4)));
	KUNIT_ASSERT_EQ(test, filter_scalar(first, XPORT_FILTER_IOC_ENABLE, 0), 0L);
	KUNIT_EXPECT_EQ(test, filter_readl(XPORT_INT_ENB_ADDR0), preserved | XPORT_IRQ0_FILTER_NOTIFY);
	KUNIT_ASSERT_EQ(test, filter_scalar(second, XPORT_FILTER_IOC_ENABLE, 0), 0L);
	KUNIT_EXPECT_EQ(test, filter_readl(XPORT_INT_ENB_ADDR0), preserved);
	KUNIT_ASSERT_EQ(test, filter_scalar(low, XPORT_FILTER_IOC_ENABLE, 0), 0L);
	KUNIT_EXPECT_EQ(test, filter_readl(XPORT_INT_ENB_ADDR1), (u32)BIT(4));
}

static void clear_pauses_the_mcu_and_zeros_only_the_mapped_filter_extent(struct kunit *test)
{
	struct filter_file *handle = open_filter(test, 36);
	u32 base = get_filter_buf_base_addr(36), size = get_filter_buf_size(36);
	u8 *buffer = model->memory + base - XPORT_MEM_BASE;
	unsigned int writes;

	KUNIT_ASSERT_NOT_NULL(test, handle);
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_ES), 0L);
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_ENABLE, 1), 0L);
	writes = model->ported->pointer_writes;
	model->ported->stalled = model->ported->posted + 2; /* Read EN, then stall disable ACK. */
	KUNIT_EXPECT_EQ(test, handle->file->f_op->unlocked_ioctl(handle->file, XPORT_FLT_IOC_CLEAR, 0), (long)-ETIMEDOUT);
	KUNIT_EXPECT_EQ(test, model->clears, 0U);
	KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, writes);
	model->ported->stalled = 0;
	KUNIT_ASSERT_EQ(test, handle->file->f_op->unlocked_ioctl(handle->file, XPORT_FLT_IOC_CLEAR, 0), 0L);
	KUNIT_EXPECT_EQ(test, model->clears, 1U);
	KUNIT_EXPECT_FALSE(test, model->bad_clear);
	KUNIT_EXPECT_PTR_EQ(test, memchr_inv(buffer, 0, size), NULL);
	KUNIT_EXPECT_EQ(test, buffer[-1], (u8)0xa5);
	KUNIT_EXPECT_EQ(test, buffer[size], (u8)0xa5);
	KUNIT_EXPECT_EQ(test, model->ported->firmware[FLT_EN_ADDR(36)], 2U); /* Late pause completed; retry keeps it stopped. */
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_ENABLE, 1), 0L);
	KUNIT_ASSERT_EQ(test, filter_ioctl(handle->file, XPORT_FLT_IOC_CLEAR, 0), 0L);
	KUNIT_EXPECT_EQ(test, model->ported->firmware[FLT_EN_ADDR(36)], (u32)(BIT(31) | 2));
	KUNIT_EXPECT_EQ(test, model->clears, 2U);
}

static void crc_controls_propagate_values_and_can_clear_save_without_clobbering_other_bits(struct kunit *test)
{
	struct filter_file *handle = open_filter(test, 0);
	xport_ioctl_params parameters = { .filter_crc_en = 1, .filter_crc_save = 1, .filter_crc_idx = 63 };
	u32 address = MIPS_CHL_CRC_EN(16);

	KUNIT_ASSERT_NOT_NULL(test, handle);
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &parameters, sizeof(parameters)), 0UL);
	KUNIT_ASSERT_EQ(test, filter_ioctl(handle->file, XPORT_FILTER_IOC_CRC_ENABLE, (unsigned long)model->user), 0L);
	KUNIT_EXPECT_EQ(test, model->ported->firmware[address], 0xffU);
	parameters.filter_crc_save = 0;
	model->ported->firmware[address] = 0xdead00ff;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &parameters, sizeof(parameters)), 0UL);
	KUNIT_ASSERT_EQ(test, filter_ioctl(handle->file, XPORT_FILTER_IOC_SAVE_ENABLE, (unsigned long)model->user), 0L);
	KUNIT_EXPECT_EQ(test, model->ported->firmware[address], 0xdead00bfU);
	KUNIT_ASSERT_EQ(test, xport_filter_crc_disable(0), 0);
	KUNIT_EXPECT_EQ(test, xport_filter_crc_is_enable(0), 0);
	KUNIT_ASSERT_EQ(test, xport_filter_crc_enable(0), 0);
	KUNIT_EXPECT_EQ(test, xport_filter_crc_is_enable(0), 1);
	parameters.filter_crc_notify_en = 1;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &parameters, sizeof(parameters)), 0UL);
	KUNIT_ASSERT_EQ(test, filter_ioctl(handle->file, XPORT_FILTER_IOC_CRC_NTF_ENB, (unsigned long)model->user), 0L);
	KUNIT_EXPECT_EQ(test, model->ported->firmware[MIPS_CHL_CRC_NOTIFY_EN(16)], (u32)BIT(31));
}

static void frontend_usercopy_and_invalid_arguments_never_publish_partial_control(struct kunit *test)
{
	struct filter_file *handle = open_filter(test, 0);
	const unsigned int commands[] = { XPORT_FILTER_IOC_PID0, XPORT_FILTER_IOC_FILTER,
		XPORT_FILTER_IOC_TYPE, XPORT_FILTER_IOC_ENABLE, XPORT_FILTER_IOC_CRC_ENABLE,
		XPORT_FILTER_IOC_CRC_NTF_ENB, XPORT_FILTER_IOC_SAVE_ENABLE,
		XPORT_FILTER_IOC_QUERY_NUM, XPORT_FILTER_IOC_QUERY_SIZE,
		XPORT_FILTER_IOC_BUFFER_LOWADDR, XPORT_FILTER_IOC_BUFFER_UPADDR,
		XPORT_FILTER_IOC_BUFFER_RP_ADDR, XPORT_FILTER_IOC_BUFFER_WP_ADDR };
	unsigned int posted;
	u32 value;

	KUNIT_ASSERT_NOT_NULL(test, handle);
	posted = model->ported->posted;
	for (unsigned int i = 0; i < ARRAY_SIZE(commands); i++)
		KUNIT_EXPECT_EQ_MSG(test, filter_ioctl(handle->file, commands[i], 1), (long)-EFAULT, "command %#x", commands[i]);
	KUNIT_EXPECT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_TYPE, 4), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_ENABLE, 2), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_PID1, 0x80000042), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, filter_ioctl(handle->file, _IOW('z', 254, int), 0), (long)-ENOTTY);
	KUNIT_EXPECT_EQ(test, model->ported->posted, posted);
	KUNIT_ASSERT_EQ(test, filter_ioctl(handle->file, XPORT_FILTER_IOC_BUFFER_UPADDR, (unsigned long)model->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&value, model->user, sizeof(value)), 0UL);
	KUNIT_EXPECT_EQ(test, value, get_filter_buf_top_addr(0));
}

static void duplicate_open_and_shared_file_references_preserve_exclusive_filter_ownership(struct kunit *test)
{
	struct filter_file *first = open_filter(test, 0), *alias = kunit_kzalloc(test, sizeof(*alias), GFP_KERNEL);
	struct file *duplicate;
	unsigned int posted;

	KUNIT_ASSERT_NOT_NULL(test, first);
	KUNIT_ASSERT_NOT_NULL(test, alias);
	posted = model->ported->posted;
	scoped_with_init_fs()
		duplicate = filp_open("/dev/cnc_filter_kunit_0", O_RDWR, 0);
	KUNIT_EXPECT_TRUE(test, IS_ERR(duplicate));
	if (!IS_ERR(duplicate))
		filp_close(duplicate, NULL);
	else
		KUNIT_EXPECT_EQ(test, PTR_ERR(duplicate), (long)-EBUSY);
	KUNIT_EXPECT_EQ(test, model->ported->posted, posted);
	alias->file = get_file(first->file);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, close_filter, alias), 0);
	close_filter(first);
	KUNIT_EXPECT_TRUE(test, test_bit(0, xport_filter_opened));
	KUNIT_EXPECT_EQ(test, model->ported->posted, posted);
	close_filter(alias);
	KUNIT_EXPECT_FALSE(test, test_bit(0, xport_filter_opened));
	KUNIT_ASSERT_NOT_NULL(test, open_filter(test, 0));
}

static void failed_open_and_release_reset_allow_only_acknowledged_retry(struct kunit *test)
{
	struct file *failed;
	struct filter_file *handle;
	unsigned int writes;

	model->ported->stalled = 1;
	scoped_with_init_fs()
		failed = filp_open("/dev/cnc_filter_kunit_0", O_RDWR, 0);
	KUNIT_ASSERT_TRUE(test, IS_ERR(failed));
	KUNIT_EXPECT_EQ(test, PTR_ERR(failed), (long)-ETIMEDOUT);
	KUNIT_EXPECT_FALSE(test, test_bit(0, xport_filter_opened));
	KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, 0U);
	model->ported->stalled = 0;
	handle = open_filter(test, 0);
	KUNIT_ASSERT_NOT_NULL(test, handle);
	writes = model->ported->pointer_writes;
	model->ported->stalled = model->ported->posted + 1;
	filp_close(handle->file, NULL);
	handle->file = NULL;
	flush_delayed_fput();
	KUNIT_EXPECT_FALSE(test, test_bit(0, xport_filter_opened));
	KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, writes);
	scoped_with_init_fs()
		failed = filp_open("/dev/cnc_filter_kunit_0", O_RDWR, 0);
	KUNIT_ASSERT_TRUE(test, IS_ERR(failed));
	KUNIT_EXPECT_EQ(test, PTR_ERR(failed), (long)-ETIMEDOUT);
	model->ported->stalled = 0;
	KUNIT_ASSERT_NOT_NULL(test, open_filter(test, 0));
}

static void firmware_reset_clears_irq_refs_and_requires_output_reconfiguration(struct kunit *test)
{
	spinlock_t lock;
	u32 preserved = BIT(4) | XPORT_IRQ0_CRC_NOTIFY;

	spin_lock_init(&lock);
	KUNIT_ASSERT_EQ(test, xport_filter_set_type(32, FILTER_TYPE_TS), 0);
	KUNIT_ASSERT_EQ(test, xport_filter_enable(32, &lock), 0);
	filter_writel(XPORT_INT_ENB_ADDR0, preserved | XPORT_IRQ0_FILTER_NOTIFY);
	memset(model->ported->firmware, 0, sizeof(model->ported->firmware)); /* Simulated MCU replacement. */
	xport_filter_firmware_reset();
	KUNIT_EXPECT_EQ(test, filter_readl(XPORT_INT_ENB_ADDR0), preserved);
	KUNIT_EXPECT_EQ(test, filter_readl(XPORT_INT_ENB_ADDR1), 0U);
	KUNIT_EXPECT_EQ(test, xport_filter_enable(32, &lock), -EINVAL);
	KUNIT_ASSERT_EQ(test, xport_filter_set_type(32, FILTER_TYPE_TS), 0);
	KUNIT_EXPECT_EQ(test, xport_filter_enable(32, &lock), 0);
}

struct filter_worker {
	struct task_struct *task;
	struct filter_file *handle;
	struct completion entered, done;
	unsigned int operation;
	u8 mask[24];
	long result;
};

static int run_filter_worker(void *argument)
{
	struct filter_worker *worker = argument;

	allow_signal(SIGUSR1);
	kthread_use_mm(model->mm);
	complete(&worker->entered);
	if (!worker->operation)
		worker->result = filter_scalar(worker->handle, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_TS);
	else if (worker->operation == 1)
		worker->result = filter_ioctl(worker->handle->file, XPORT_FILTER_IOC_FILTER, (unsigned long)model->user + 512);
	else if (worker->operation == 2)
		worker->result = xport_filter_set_filter(0, worker->mask, worker->mask + 12);
	else if (worker->operation == 3) {
		loff_t offset = 0;

		worker->result = xport_read(worker->handle->file, model->user, 13, &offset);
	} else
		worker->result = filter_ioctl(worker->handle->file, XPORT_FLT_IOC_CLEAR, 0);
	kthread_unuse_mm(model->mm);
	complete(&worker->done);
	return 0;
}

static void stop_filter_worker(void *argument)
{
	struct filter_worker *worker = argument;

	model->hold_at = 0;
	model->ported->stalled = 0;
	WRITE_ONCE(model->hold_copy, false);
	complete_all(&model->copy_release);
	complete_all(&model->release);
	kthread_stop(worker->task);
	put_task_struct(worker->task);
}
static void put_filter_mm(void *argument) { mmput(argument); }

static void start_filter_worker(struct kunit *test, struct filter_worker *worker,
				struct filter_file *handle, unsigned int operation)
{
	worker->handle = handle;
	worker->operation = operation;
	for (unsigned int i = 0; i < sizeof(worker->mask); i++)
		worker->mask[i] = i;
	init_completion(&worker->entered);
	init_completion(&worker->done);
	worker->task = kthread_create(run_filter_worker, worker, "cnc-filter-control");
	KUNIT_ASSERT_FALSE(test, IS_ERR(worker->task));
	get_task_struct(worker->task);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_filter_worker, worker), 0);
	wake_up_process(worker->task);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&worker->entered, HZ), 0UL);
}

static struct filter_worker *new_filter_workers(struct kunit *test)
{
	struct filter_worker *workers = kunit_kcalloc(test, 2, sizeof(*workers), GFP_KERNEL);

	if (!workers)
		return NULL;
	model->mm = current->mm;
	mmget(model->mm);
	return kunit_add_action_or_reset(test, put_filter_mm, model->mm) ? NULL : workers;
}

static void file_type_waits_for_ack_and_concurrent_controls_do_not_interleave(struct kunit *test)
{
	struct filter_file *handle = open_filter(test, 0);
	struct filter_worker *workers = new_filter_workers(test);
	u8 mask[24];
	unsigned int held;

	KUNIT_ASSERT_NOT_NULL(test, handle);
	KUNIT_ASSERT_NOT_NULL(test, workers);
	memset(mask, 0x5a, sizeof(mask));
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user + 512, mask, sizeof(mask)), 0UL);
	model->hold_at = held = model->ported->posted + 2;
	start_filter_worker(test, &workers[0], handle, 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->held, HZ), 0UL);
	start_filter_worker(test, &workers[1], handle, 1);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&workers[1].done, 1), 0UL);
	KUNIT_EXPECT_EQ(test, ((XPORT_DEV *)handle->file->private_data)->filter_type, (int)FILTER_TYPE_NUKOWN);
	KUNIT_EXPECT_FALSE(test, test_bit(0, filter_type_valid));
	KUNIT_EXPECT_EQ(test, model->ported->posted, held);
	complete_all(&model->release);
	for (unsigned int i = 0; i < 2; i++) {
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[i].done, HZ), 0UL);
		KUNIT_EXPECT_EQ(test, workers[i].result, 0L);
	}
	KUNIT_EXPECT_EQ(test, ((XPORT_DEV *)handle->file->private_data)->filter_type, (int)FILTER_TYPE_TS);
	for (unsigned int i = 0; i < 6; i++) {
		KUNIT_EXPECT_EQ(test, model->ported->commands[held + i].command, (u32)FLT_FLT0_ADDR(0) + i);
		KUNIT_EXPECT_EQ(test, model->ported->commands[held + i].value, 0x5a5a5a5aU);
	}
}

static void interrupted_mailbox_lock_wait_emits_no_partial_mask_commands(struct kunit *test)
{
	struct filter_file *handle = open_filter(test, 0);
	struct filter_worker *workers = new_filter_workers(test);
	unsigned int held;

	KUNIT_ASSERT_NOT_NULL(test, handle);
	KUNIT_ASSERT_NOT_NULL(test, workers);
	model->hold_at = held = model->ported->posted + 2;
	start_filter_worker(test, &workers[0], handle, 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->held, HZ), 0UL);
	start_filter_worker(test, &workers[1], handle, 2);
	KUNIT_EXPECT_EQ(test, send_sig(SIGUSR1, workers[1].task, 1), 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[1].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[1].result, (long)-ERESTARTSYS);
	KUNIT_EXPECT_EQ(test, model->ported->posted, held);
	complete_all(&model->release);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[0].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, 0L);
}

struct filter_irq_wait {
	wait_queue_entry_t entry;
	unsigned int count;
};
struct filter_irq_probe {
	struct filter_irq_wait waiters[MAX_FILTER_NUM];
	unsigned int registered;
};
static int count_filter_wakeup(struct wait_queue_entry *entry, unsigned int mode, int flags, void *key)
{
	struct filter_irq_wait *waiter = container_of(entry, struct filter_irq_wait, entry);

	waiter->count++;
	return 1;
}
static void remove_filter_irq_waiters(void *argument)
{
	struct filter_irq_probe *probe = argument;

	for (unsigned int i = 0; i < probe->registered; i++)
		remove_wait_queue(&filter_wait_queue[i], &probe->waiters[i].entry);
}

static void production_irq_handlers_wake_all_63_filter_queues_and_bound_the_high_bitmap(struct kunit *test)
{
	struct filter_irq_probe *probe = kunit_kzalloc(test, sizeof(*probe), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, probe);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, remove_filter_irq_waiters, probe), 0);
	for (unsigned int i = 0; i < MAX_FILTER_NUM; i++) {
		init_waitqueue_func_entry(&probe->waiters[i].entry, count_filter_wakeup);
		add_wait_queue(&filter_wait_queue[i], &probe->waiters[i].entry);
		probe->registered++;
	}
	filter_writel(XPORT_INT_REG_ADDR1, 0xffffffff);
	KUNIT_EXPECT_EQ(test, xport_irq1(0, NULL), (irqreturn_t)IRQ_HANDLED);
	filter_writel(XPORT_INT_REG_ADDR0, XPORT_IRQ0_FILTER_NOTIFY);
	filter_writel(XPORT_INT_EXT_ADDR, 0x7fffffff);
	KUNIT_EXPECT_EQ(test, xport_irq0(0, NULL), (irqreturn_t)IRQ_HANDLED);
	for (unsigned int i = 0; i < MAX_FILTER_NUM; i++)
		KUNIT_EXPECT_EQ_MSG(test, probe->waiters[i].count, 1U, "filter %u", i);
	KUNIT_EXPECT_EQ(test, filter_readl(XPORT_INT_EXT_ADDR), 0U);
	filter_writel(XPORT_INT_EXT_ADDR, BIT(31)); /* Bit 31 would address nonexistent filter 63. */
	KUNIT_EXPECT_EQ(test, xport_irq0(0, NULL), (irqreturn_t)IRQ_HANDLED);
	for (unsigned int i = 0; i < MAX_FILTER_NUM; i++)
		KUNIT_EXPECT_EQ(test, probe->waiters[i].count, 1U);
	KUNIT_EXPECT_EQ(test, filter_readl(XPORT_INT_EXT_ADDR), 0U);
	KUNIT_EXPECT_FALSE(test, model->ported->bad_access);
}

static void sdk_arm_payload_snapshots_match_and_four_legacy_bugs_are_corrected(struct kunit *test)
{
	u8 *actual = kunit_kmalloc(test, PAYLOAD_ORACLE_BYTES, GFP_KERNEL);
	u32 compatible = 0, corrected = 0;

	KUNIT_ASSERT_NOT_NULL(test, actual);
	for (u32 id = 0; id < ARRAY_SIZE(payload_scenarios); id++) {
		const struct payload_scenario *s = &payload_scenarios[id];
		const struct firmware *oracle;
		const u32 *words;
		u32 original_rp, wanted_rp, base = get_filter_buf_base_addr(s->index);
		u32 top = get_filter_buf_top_addr(s->index);
		int ready, result, wanted;
		char name[64];

		snprintf(name, sizeof(name), "cnc-filter-payload/%02u.bin", id);
		KUNIT_ASSERT_EQ(test, request_firmware(&oracle, name, &filter_fixture_device->dev), 0);
		KUNIT_ASSERT_EQ(test, oracle->size, (size_t)(PAYLOAD_ORACLE_WORDS * 4 + PAYLOAD_ORACLE_BYTES));
		words = (const u32 *)oracle->data;
		KUNIT_ASSERT_EQ(test, words[0], (u32)PAYLOAD_ORACLE_MAGIC);
		KUNIT_ASSERT_EQ(test, words[1], id);
		KUNIT_ASSERT_EQ(test, words[6], s->difference);
		KUNIT_ASSERT_EQ(test, words[7], 4U);
		xport_filter_firmware_reset();
		memset(model->memory, 0xa5, XPORT_MEM_SIZE);
		memset(actual, 0xcc, PAYLOAD_ORACLE_BYTES);
		KUNIT_ASSERT_EQ(test, copy_to_user(model->user, actual, PAYLOAD_ORACLE_BYTES), 0UL);
		payload_prepare(s, model->memory);
		original_rp = get_xport_filter_rp(s->index);
		ready = payload_ready(s);
		/* Unlike the SDK, readiness must never consume data. */
		KUNIT_EXPECT_EQ(test, get_xport_filter_rp(s->index), original_rp);
		result = payload_read(s, model->user);
		KUNIT_ASSERT_EQ(test, copy_from_user(actual, model->user, PAYLOAD_ORACLE_BYTES), 0UL);
		KUNIT_EXPECT_EQ(test, get_xport_filter_wp(s->index), words[5]);
		if (!s->difference) {
			KUNIT_EXPECT_EQ_MSG(test, ready, (int)words[2], "vector %u readiness", id);
			KUNIT_EXPECT_EQ_MSG(test, result, (int)words[3], "vector %u read", id);
			KUNIT_EXPECT_EQ_MSG(test, get_xport_filter_rp(s->index), words[4], "vector %u RP", id);
			KUNIT_EXPECT_MEMEQ(test, actual, oracle->data + PAYLOAD_ORACLE_WORDS * 4, PAYLOAD_ORACLE_BYTES);
			compatible++;
		} else {
			wanted = s->first;
			wanted_rp = payload_next(original_rp, s->kind == PAYLOAD_TS ? s->first : 4096, base, top);
			switch (s->difference) {
			case PAYLOAD_VIDEO:
				KUNIT_EXPECT_EQ(test, (int)words[2], 6);
				KUNIT_EXPECT_EQ(test, (int)words[3], 6);
				wanted += s->second;
				wanted_rp = payload_next(original_rp, 8192, base, top);
				break;
			case PAYLOAD_SHORT_PES:
				wanted = s->request;
				KUNIT_EXPECT_EQ(test, (int)words[3], wanted);
				KUNIT_EXPECT_NE(test, words[4], original_rp);
				wanted_rp = original_rp;
				break;
			case PAYLOAD_PADDING:
				KUNIT_EXPECT_EQ(test, (int)words[3], (int)s->first);
				wanted = s->declared + 6;
				break;
			case PAYLOAD_SHORT_TS:
				KUNIT_EXPECT_EQ(test, (int)words[3], -1);
				break;
			}
			KUNIT_EXPECT_EQ(test, result, wanted);
			KUNIT_EXPECT_EQ(test, get_xport_filter_rp(s->index), wanted_rp);
			/* Corrected output is independently assembled from the input recipe. */
			for (int i = 0; i < wanted; i++) {
				u32 bucket = i < s->first ? original_rp : payload_next(original_rp, 4096, base, top);
				u32 offset = i < s->first ? i : i - s->first;
				u32 physical = s->kind == PAYLOAD_TS ? payload_next(original_rp, i, base, top) : bucket;
				u32 address = (physical & 0x7fffffff) - XPORT_MEM_BASE;

				KUNIT_EXPECT_EQ(test, actual[i], model->memory[address + (s->kind == PAYLOAD_TS ? 0 : offset + 4)]);
			}
			corrected++;
		}
		release_firmware(oracle);
	}
	KUNIT_EXPECT_EQ(test, compatible, 17U);
	KUNIT_EXPECT_EQ(test, corrected, 4U);
	KUNIT_EXPECT_FALSE(test, model->bad_payload_access);
}

static void set_payload_ring(unsigned int index, u32 rp, u32 wp)
{
	filter_writel(FLT_BUF_RP_ADDR(index), rp);
	filter_writel(FLT_BUF_WP_ADDR(index), wp);
}
static u32 next_payload(unsigned int index, u32 pointer, u32 bytes)
{
	return payload_next(pointer, bytes, get_filter_buf_base_addr(index), get_filter_buf_top_addr(index));
}

static void invalid_ring_pointers_never_reach_payload_memory(struct kunit *test)
{
	for (unsigned int index = 0; index < MAX_FILTER_NUM; index++) {
		u32 base = get_filter_buf_base_addr(index), top = get_filter_buf_top_addr(index);
		u32 invalid[][2] = { {base - 1, base}, {base, top + 1}, {base + 188, base},
			{base, (base + 188) | BIT(31)}, {top + 4, base} };

		for (u32 j = 0; j < ARRAY_SIZE(invalid); j++) {
			unsigned int accesses = model->payload_accesses;

			set_payload_ring(index, invalid[j][0], invalid[j][1]);
			KUNIT_EXPECT_EQ(test, xport_filter_check_data_size(index), -EIO);
			KUNIT_EXPECT_EQ(test, xport_filter_check_section_number(index), -EIO);
			KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(index), -EIO);
			KUNIT_EXPECT_EQ(test, xport_filter_read_data(index, model->user, 188), -EIO);
			KUNIT_EXPECT_EQ(test, xport_filter_read_section_data(index, model->user, 4096), -EIO);
			KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(index, model->user, 4096), -EIO);
			KUNIT_EXPECT_EQ(test, model->payload_accesses, accesses);
			KUNIT_EXPECT_EQ(test, get_xport_filter_rp(index), invalid[j][0]);
		}
	}
	KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(63), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_filter_read_data(~0U, model->user, 188), -EINVAL);
	KUNIT_EXPECT_FALSE(test, model->bad_payload_access || model->ported->bad_access);
}

static void top_sentinel_full_and_empty_ring_phases_are_bounded(struct kunit *test)
{
	for (unsigned int index = 0; index < MAX_FILTER_NUM; index++) {
		u32 base = get_filter_buf_base_addr(index), top = get_filter_buf_top_addr(index);
		u32 size = get_filter_buf_size(index);

		set_payload_ring(index, top, (base + 188) | BIT(31));
		KUNIT_EXPECT_EQ(test, xport_filter_check_data_size(index), 188);
		KUNIT_EXPECT_EQ(test, xport_filter_read_data(index, model->user, 188), 188);
		KUNIT_EXPECT_EQ(test, get_xport_filter_rp(index), (base + 188) | BIT(31));
		set_payload_ring(index, base, top);
		KUNIT_EXPECT_EQ(test, xport_filter_check_data_size(index), (int)(size / 188 * 188));
		set_payload_ring(index, top, base | BIT(31));
		KUNIT_EXPECT_EQ(test, xport_filter_check_data_size(index), 0);
		set_payload_ring(index, base, base);
		KUNIT_EXPECT_EQ(test, xport_filter_read_data(index, model->user, 188), 0);
	}
	KUNIT_EXPECT_FALSE(test, model->bad_payload_access);
}

static void section_size_queries_errors_and_wrap_preserve_complete_buckets(struct kunit *test)
{
	u8 *actual = kunit_kmalloc(test, 4096, GFP_KERNEL);
	struct payload_scenario s = { PAYLOAD_SECTION, 62, 4096, 4096, 0, 0, 0, 8192 };
	u32 base = get_filter_buf_base_addr(62), rp, wp, writes;
	u8 *section;

	KUNIT_ASSERT_NOT_NULL(test, actual);
	payload_prepare(&s, model->memory);
	rp = get_xport_filter_rp(62);
	wp = get_xport_filter_wp(62);
	writes = model->ported->pointer_writes;
	KUNIT_EXPECT_EQ(test, xport_filter_check_section_size(62), 4096);
	KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, writes);
	KUNIT_EXPECT_EQ(test, xport_filter_read_section_data(62, model->user, 4095), -EMSGSIZE);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(62), rp);
	KUNIT_EXPECT_EQ(test, xport_filter_read_section_data(62, (void __user *)1, 4096), -EFAULT);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(62), rp);
	model->fail_allocation = true;
	KUNIT_EXPECT_EQ(test, xport_filter_read_section_data(62, model->user, 8192), -ENOMEM);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(62), rp);
	model->fail_allocation = false;
	KUNIT_ASSERT_EQ(test, xport_filter_read_section_data(62, model->user, 8192), 4096);
	KUNIT_ASSERT_EQ(test, copy_from_user(actual, model->user, 4096), 0UL);
	KUNIT_EXPECT_MEMEQ(test, actual, model->memory + (rp & FILTER_ADDRESS) - XPORT_MEM_BASE, 4096);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(62), base | BIT(31));
	set_payload_ring(62, rp, wp);
	section = model->memory + rp - XPORT_MEM_BASE;
	section[1] = 0xbf;
	section[2] = 0xff; /* 4098 bytes cannot fit in one 4096-byte bucket. */
	KUNIT_EXPECT_EQ(test, xport_filter_check_section_size(62), -EBADMSG);
	KUNIT_EXPECT_EQ(test, xport_filter_read_section_data(62, model->user, 8192), -EBADMSG);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(62), rp);
	set_payload_ring(62, base, base + 4095);
	KUNIT_EXPECT_EQ(test, xport_filter_check_section_size(62), 0);
	KUNIT_EXPECT_EQ(test, xport_filter_read_section_data(62, model->user, 8192), 0);
	set_payload_ring(62, base + 1, base + 8192);
	KUNIT_EXPECT_EQ(test, xport_filter_check_section_size(62), -EIO);
	KUNIT_EXPECT_FALSE(test, model->bad_payload_access);
}

static void wrapped_ts_usercopy_and_allocation_failures_do_not_consume_data(struct kunit *test)
{
	struct payload_scenario s = { PAYLOAD_TS, 31, 100, 564, 0, 0, 0, 8192 };
	u8 actual[564];
	u32 rp;

	payload_prepare(&s, model->memory);
	rp = get_xport_filter_rp(31);
	/* Cross a real user VMA boundary after copying the first four bytes. */
	KUNIT_EXPECT_EQ(test, xport_filter_read_data(31, model->user + 8188, 564), -EFAULT);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(31), rp);
	model->fail_allocation = true;
	KUNIT_EXPECT_EQ(test, xport_filter_read_data(31, model->user, 8192), -ENOMEM);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(31), rp);
	model->fail_allocation = false;
	KUNIT_ASSERT_EQ(test, xport_filter_read_data(31, model->user, 8192), 564);
	KUNIT_ASSERT_EQ(test, copy_from_user(actual, model->user, 564), 0UL);
	for (u32 i = 0; i < sizeof(actual); i++)
		KUNIT_EXPECT_EQ(test, actual[i], (u8)(i * 29 + 11));
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(31), next_payload(31, rp, 564));
	KUNIT_EXPECT_FALSE(test, model->bad_payload_access);
}

static void short_pes_reads_reassemble_the_packet_across_wrap_and_copy_faults(struct kunit *test)
{
	struct payload_scenario s = { PAYLOAD_PES, 36, 4096, 4092, 40, 4126, 0, 8192 };
	u8 *actual = kunit_kmalloc(test, 4132, GFP_KERNEL), *expected = kunit_kmalloc(test, 4132, GFP_KERNEL);
	u32 rp, next, copied = 0;

	KUNIT_ASSERT_NOT_NULL(test, actual);
	KUNIT_ASSERT_NOT_NULL(test, expected);
	payload_prepare(&s, model->memory);
	rp = get_xport_filter_rp(36);
	next = next_payload(36, rp, 4096);
	memcpy(expected, model->memory + rp - XPORT_MEM_BASE + 4, 4092);
	memcpy(expected + 4092, model->memory + (next & FILTER_ADDRESS) - XPORT_MEM_BASE + 4, 40);
	while (copied < 4132) {
		u32 count = min(4132U - copied, copied % 101 + 1), old_rp = get_xport_filter_rp(36);
		struct filter_pes_cursor before = filter_pes[36];

		KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(36), (int)(4132 - copied));
		KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(36, model->user + 8188, count + 4), -EFAULT);
		KUNIT_EXPECT_EQ(test, get_xport_filter_rp(36), old_rp);
		KUNIT_EXPECT_MEMEQ(test, &filter_pes[36], &before, sizeof(before));
		KUNIT_ASSERT_EQ(test, xport_filter_read_pes_data(36, model->user, count), (int)count);
		KUNIT_ASSERT_EQ(test, copy_from_user(actual + copied, model->user, count), 0UL);
		copied += count;
		if (copied < 4092)
			KUNIT_EXPECT_EQ(test, get_xport_filter_rp(36), rp);
	}
	KUNIT_EXPECT_MEMEQ(test, actual, expected, 4132);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(36), next_payload(36, rp, 8192));
	KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(36), 0);
	KUNIT_EXPECT_FALSE(test, filter_pes[36].valid || model->bad_payload_access);
}

static void pes_queries_are_passive_and_orphan_cleanup_makes_progress(struct kunit *test)
{
	u32 base = get_filter_buf_base_addr(0), writes;

	payload_bucket(model->memory, base, 20, 0, 0, 0);
	set_payload_ring(0, base, base + 4096);
	writes = model->ported->pointer_writes;
	for (u32 i = 0; i < 5; i++) {
		KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), 0);
		KUNIT_EXPECT_EQ(test, xport_filter_pes_poll(0), 1);
	}
	KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, writes);
	KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 8192), -EAGAIN);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base + 4096);
	KUNIT_EXPECT_EQ(test, xport_filter_pes_poll(0), 0);
	payload_bucket(model->memory, base + 4096, 10, 1, 20, 0);
	set_payload_ring(0, base + 4096, base + 8192);
	writes = model->ported->pointer_writes;
	KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), 0);
	KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 8192), 0);
	KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, writes);
	payload_bucket(model->memory, base + 8192, 16, 0, 0, 10);
	filter_writel(FLT_BUF_WP_ADDR(0), base + 12288);
	KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), 26);
	KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 8192), 26);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base + 12288);
}

static void malformed_pes_headers_and_truncation_are_recoverable(struct kunit *test)
{
	u32 base = get_filter_buf_base_addr(0);
	u32 bad[] = {0, 3, 4097, 0x10009, 0x1000a};

	for (u32 i = 0; i < ARRAY_SIZE(bad); i++) {
		memcpy(model->memory + base - XPORT_MEM_BASE, &bad[i], 4);
		set_payload_ring(0, base, base + 4096);
		KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), -EBADMSG);
		KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base);
		KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 8192), -EBADMSG);
		KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base + 4096);
	}
	payload_bucket(model->memory, base, 10, 1, 100, 0); /* Truncated by a new SOP. */
	payload_bucket(model->memory, base + 4096, 12, 1, 6, 0);
	set_payload_ring(0, base, base + 8192);
	KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), -EBADMSG);
	KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 8192), -EBADMSG);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base + 4096);
	KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 8192), 12);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base + 8192);
	KUNIT_EXPECT_FALSE(test, model->bad_payload_access);
}

static void full_pes_ring_is_bounded_and_orphan_prefix_is_freed_before_overflow(struct kunit *test)
{
	u32 base = get_filter_buf_base_addr(0), top = get_filter_buf_top_addr(0), size = top - base;

	payload_bucket(model->memory, base, 10, 1, 0, 0);
	for (u32 p = base + 4096; p < top; p += 4096)
		payload_bucket(model->memory, p, 0, 0, 0, 0);
	set_payload_ring(0, base, base | BIT(31));
	KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), -EOVERFLOW);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base);
	KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 8192), -EOVERFLOW);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base | BIT(31));
	payload_bucket(model->memory, base, 10, 0, 0, 0);
	payload_bucket(model->memory, base + 4096, 10, 1, 0, 0);
	set_payload_ring(0, base, base | BIT(31));
	KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), 0);
	KUNIT_EXPECT_EQ(test, xport_filter_pes_poll(0), 1);
	KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 8192), -EAGAIN);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base + 4096);
	KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), 0);
	KUNIT_EXPECT_EQ(test, size % 4096, 0U);
	KUNIT_EXPECT_FALSE(test, model->bad_payload_access);
}

static void pes_allocation_fault_and_control_resets_preserve_or_invalidate_the_cursor(struct kunit *test)
{
	struct payload_scenario s = { PAYLOAD_PES, 0, 0, 100, 0, 94, 0, 8192 };
	spinlock_t lock;
	u32 base = get_filter_buf_base_addr(0);

	spin_lock_init(&lock);
	for (u32 operation = 0; operation < 6; operation++) {
		KUNIT_ASSERT_EQ(test, xport_filter_set_type(0, FILTER_TYPE_PES), 0);
		payload_prepare(&s, model->memory);
		model->fail_allocation = true;
		KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 13), -ENOMEM);
		KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base);
		model->fail_allocation = false;
		KUNIT_ASSERT_EQ(test, xport_filter_read_pes_data(0, model->user, 13), 13);
		KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), 87);
		switch (operation) {
		case 0: KUNIT_ASSERT_EQ(test, xport_filter_reset(0), 0); break;
		case 1: KUNIT_ASSERT_EQ(test, xport_filter_set_type(0, FILTER_TYPE_TS), 0); break;
		case 2: KUNIT_ASSERT_EQ(test, xport_filter_enable(0, &lock), 0);
			KUNIT_ASSERT_EQ(test, xport_filter_disable(0, &lock), 0); break;
		case 3: KUNIT_ASSERT_EQ(test, xport_filter_clear_buffer(0), 0); break;
		case 4: xport_filter_firmware_reset(); set_payload_ring(0, base, base); break;
		case 5: KUNIT_ASSERT_EQ(test, xport_filter_disable(0, &lock), 0); break;
		}
		KUNIT_EXPECT_FALSE(test, filter_pes[0].valid);
		KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), 0);
	}
}

static void vfs_read_and_poll_report_payload_errors_and_allow_pes_resynchronization(struct kunit *test)
{
	struct filter_file *handle = open_filter(test, 0);
	u32 base = get_filter_buf_base_addr(0), writes;
	loff_t position = 0;

	KUNIT_ASSERT_NOT_NULL(test, handle);
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_TS), 0L);
	set_payload_ring(0, base - 1, base + 4096);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->read(handle->file, model->user, 188, &position), (ssize_t)-EIO);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->poll(handle->file, NULL), (__poll_t)POLLERR);
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_SECTION), 0L);
	payload_bucket(model->memory, base, 0, 0, 0, 0);
	model->memory[base - XPORT_MEM_BASE + 1] = 0xbf;
	model->memory[base - XPORT_MEM_BASE + 2] = 0xff;
	set_payload_ring(0, base, base + 4096);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->poll(handle->file, NULL), (__poll_t)POLLERR);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->read(handle->file, model->user, 8192, &position), (ssize_t)-EBADMSG);
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_PES), 0L);
	payload_bucket(model->memory, base, 10, 0, 0, 0);
	set_payload_ring(0, base, base + 4096);
	writes = model->ported->pointer_writes;
	KUNIT_EXPECT_EQ(test, handle->file->f_op->poll(handle->file, NULL), (__poll_t)(POLLIN | POLLRDNORM));
	KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, writes);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->read(handle->file, model->user, 8192, &position), (ssize_t)-EAGAIN);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->poll(handle->file, NULL), (__poll_t)0);
}

static void diagnostic_read_checks_the_entire_reserved_span_and_real_usercopy(struct kunit *test)
{
	XPORT_DEV device = { .dev_minor = XPORT_MINOR };
	struct file file = { .private_data = &device };
	loff_t position = 0;
	u32 address, accesses;
	u8 actual[16];

	sema_init(&device.xport_sem, 1);
	KUNIT_EXPECT_EQ(test, xport_read(&file, NULL, 0, &position), 0L);
	KUNIT_EXPECT_EQ(test, xport_read(&file, (void __user *)1, 16, &position), (ssize_t)-EFAULT);
	for (u32 i = 0; i < 4; i++) {
		address = i == 0 ? XPORT_MEM_BASE - 1 : i == 1 ? XPORT_MEM_BASE + XPORT_MEM_SIZE :
			i == 2 ? XPORT_MEM_BASE + XPORT_MEM_SIZE - 8 : 0xfffffff0U;
		KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &address, 4), 0UL);
		accesses = model->payload_accesses;
		KUNIT_EXPECT_EQ(test, xport_read(&file, model->user, 16, &position), (ssize_t)-EINVAL);
		KUNIT_EXPECT_EQ(test, model->payload_accesses, accesses);
	}
	address = XPORT_MEM_BASE + XPORT_MEM_SIZE - 16;
	for (u32 i = 0; i < 16; i++)
		model->memory[XPORT_MEM_SIZE - 16 + i] = i * 19;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &address, 4), 0UL);
	model->fail_allocation = true;
	KUNIT_EXPECT_EQ(test, xport_read(&file, model->user, 16, &position), (ssize_t)-ENOMEM);
	model->fail_allocation = false;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user + 8188, &address, 4), 0UL);
	KUNIT_EXPECT_EQ(test, xport_read(&file, model->user + 8188, 16, &position), (ssize_t)-EFAULT);
	KUNIT_EXPECT_EQ(test, xport_read(&file, model->user, SIZE_MAX, &position), (ssize_t)-EINVAL);
	xport_fw_ready = false; /* Diagnostics remain available after a failed firmware load. */
	KUNIT_ASSERT_EQ(test, xport_read(&file, model->user, 16, &position), 16L);
	KUNIT_ASSERT_EQ(test, copy_from_user(actual, model->user, 16), 0UL);
	KUNIT_EXPECT_MEMEQ(test, actual, model->memory + XPORT_MEM_SIZE - 16, 16);
	KUNIT_EXPECT_FALSE(test, model->bad_payload_access);
}

static void usercopy_keeps_the_pes_owned_while_poll_and_clear_compete(struct kunit *test)
{
	struct filter_file *handle = open_filter(test, 0);
	struct filter_worker *workers = new_filter_workers(test);
	struct payload_scenario scenario = { PAYLOAD_PES, 0, 0, 100, 0, 94, 0, 8192 };
	u32 rp, writes;
	u8 actual[13], expected[13];

	KUNIT_ASSERT_NOT_NULL(test, handle);
	KUNIT_ASSERT_NOT_NULL(test, workers);
	KUNIT_ASSERT_EQ(test, filter_scalar(handle, XPORT_FILTER_IOC_TYPE, FILTER_TYPE_PES), 0L);
	payload_prepare(&scenario, model->memory);
	rp = get_xport_filter_rp(0);
	memcpy(expected, model->memory + rp - XPORT_MEM_BASE + 4, sizeof(expected));
	writes = model->ported->pointer_writes;
	WRITE_ONCE(model->hold_copy, true);
	start_filter_worker(test, &workers[0], handle, 3);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->copy_held, HZ), 0UL);
	start_filter_worker(test, &workers[1], handle, 4);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&workers[1].done, 1), 0UL);
	for (u32 i = 0; i < 32; i++) {
		KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), 100);
		KUNIT_EXPECT_EQ(test, handle->file->f_op->poll(handle->file, NULL), (__poll_t)(POLLIN | POLLRDNORM));
	}
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), rp);
	KUNIT_EXPECT_EQ(test, model->ported->pointer_writes, writes);
	KUNIT_EXPECT_FALSE(test, filter_pes[0].valid);
	WRITE_ONCE(model->hold_copy, false);
	complete(&model->copy_release);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[0].done, HZ), 0UL);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[1].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, 13L);
	KUNIT_EXPECT_EQ(test, workers[1].result, 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(actual, model->user, sizeof(actual)), 0UL);
	KUNIT_EXPECT_MEMEQ(test, actual, expected, sizeof(actual));
	KUNIT_EXPECT_FALSE(test, filter_pes[0].valid);
	KUNIT_EXPECT_EQ(test, xport_filter_check_pes_size(0), 0);
}

static void changed_cached_bucket_cannot_read_past_the_validated_packet_end(struct kunit *test)
{
	struct payload_scenario s = { PAYLOAD_PES, 0, 0, 100, 0, 94, 1, 8192 };
	u32 base = get_filter_buf_base_addr(0), header = 24;
	struct filter_pes_cursor before;

	payload_prepare(&s, model->memory);
	KUNIT_ASSERT_EQ(test, xport_filter_read_pes_data(0, model->user, 13), 13);
	before = filter_pes[0];
	/* Simulate a producer violating ownership after the original parse. */
	memcpy(model->memory + base - XPORT_MEM_BASE, &header, 4);
	model->payload_low = model->memory + base - XPORT_MEM_BASE;
	model->payload_top = model->payload_low + 4096;
	KUNIT_EXPECT_EQ(test, xport_filter_read_pes_data(0, model->user, 8192), -EBADMSG);
	KUNIT_EXPECT_EQ(test, get_xport_filter_rp(0), base);
	KUNIT_EXPECT_MEMEQ(test, &before, &filter_pes[0], sizeof(before));
	KUNIT_EXPECT_FALSE(test, model->bad_payload_access);
}

static struct kunit_case filter_cases[] = {
	KUNIT_CASE(usercopy_keeps_the_pes_owned_while_poll_and_clear_compete),
	KUNIT_CASE(changed_cached_bucket_cannot_read_past_the_validated_packet_end),
	KUNIT_CASE(sdk_arm_payload_snapshots_match_and_four_legacy_bugs_are_corrected),
	KUNIT_CASE(invalid_ring_pointers_never_reach_payload_memory),
	KUNIT_CASE(top_sentinel_full_and_empty_ring_phases_are_bounded),
	KUNIT_CASE(section_size_queries_errors_and_wrap_preserve_complete_buckets),
	KUNIT_CASE(wrapped_ts_usercopy_and_allocation_failures_do_not_consume_data),
	KUNIT_CASE(short_pes_reads_reassemble_the_packet_across_wrap_and_copy_faults),
	KUNIT_CASE(pes_queries_are_passive_and_orphan_cleanup_makes_progress),
	KUNIT_CASE(malformed_pes_headers_and_truncation_are_recoverable),
	KUNIT_CASE(full_pes_ring_is_bounded_and_orphan_prefix_is_freed_before_overflow),
	KUNIT_CASE(pes_allocation_fault_and_control_resets_preserve_or_invalidate_the_cursor),
	KUNIT_CASE(vfs_read_and_poll_report_payload_errors_and_allow_pes_resynchronization),
	KUNIT_CASE(diagnostic_read_checks_the_entire_reserved_span_and_real_usercopy),

	KUNIT_CASE(buffer_geometry_uses_adjacent_boundaries_for_all_filters),
	KUNIT_CASE(sdk_control_command_words_match_for_all_filters_and_types),
	KUNIT_CASE(invalid_controls_do_not_touch_firmware),
	KUNIT_CASE(unaligned_masks_stop_at_each_timeout_and_can_be_retried),
	KUNIT_CASE(reset_failure_never_publishes_new_pointers_and_retry_completes),
	KUNIT_CASE(vfs_enable_keeps_first_frame_and_read_preserves_it_on_copy_fault),
	KUNIT_CASE(repeated_enable_and_late_ack_retry_preserve_unread_data),
	KUNIT_CASE(shared_high_filter_irq_survives_until_its_last_user_stops),
	KUNIT_CASE(clear_pauses_the_mcu_and_zeros_only_the_mapped_filter_extent),
	KUNIT_CASE(crc_controls_propagate_values_and_can_clear_save_without_clobbering_other_bits),
	KUNIT_CASE(frontend_usercopy_and_invalid_arguments_never_publish_partial_control),
	KUNIT_CASE(duplicate_open_and_shared_file_references_preserve_exclusive_filter_ownership),
	KUNIT_CASE(failed_open_and_release_reset_allow_only_acknowledged_retry),
	KUNIT_CASE(firmware_reset_clears_irq_refs_and_requires_output_reconfiguration),
	KUNIT_CASE(file_type_waits_for_ack_and_concurrent_controls_do_not_interleave),
	KUNIT_CASE(interrupted_mailbox_lock_wait_emits_no_partial_mask_commands),
	KUNIT_CASE(production_irq_handlers_wake_all_63_filter_queues_and_bound_the_high_bitmap),
	{}
};
static struct kunit_suite filter_suite = {
	.name = "cnc1800l-media-xport-filter", .suite_init = filter_suite_init,
	.suite_exit = filter_suite_exit, .init = filter_case_init, .test_cases = filter_cases,
};
kunit_test_suite(filter_suite);
MODULE_LICENSE("GPL");
