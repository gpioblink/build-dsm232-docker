// SPDX-License-Identifier: GPL-2.0-only
/* Complete production DMA bodies, real usercopy/locks and RAM-backed I/O.
 * ARM SDK snapshots use the original 32-bit source and descriptor header.
 * No DMA engine, firmware execution or physical cache behavior is emulated.
 */
#include <kunit/test.h>
#include <linux/firmware.h>
#include <linux/completion.h>
#include <linux/fs.h>
#include <linux/iopoll.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/lockdep.h>
#include <linux/mman.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/sched/mm.h>
#include <linux/semaphore.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>

#define xport_dma_init payload_dma_init
#define xport_dma_set payload_dma_set
#define xport_dma_write payload_dma_write
#define xport_dma_direct_write payload_dma_direct_write
#define xport_dma_reset payload_dma_reset
#define xport_dma_input_check payload_dma_input_check
#define xport_dma_half_empty_check payload_dma_half_empty_check
#define xport_dma_enable payload_dma_enable
#define xport_dma_arm payload_dma_arm
#define xport_dma_channel_get payload_dma_channel_get
#define xport_dma_channel_put payload_dma_channel_put
#define xport_dma_control_idle payload_dma_control_idle
#define xport_dma_quiesce_begin payload_dma_quiesce_begin
#define xport_dma_quiesce_reset payload_dma_quiesce_reset
#define xport_dma_quiesce_end payload_dma_quiesce_end
#define xport_mips_transaction_begin payload_mips_transaction_begin
#define xport_mips_transaction_end payload_mips_transaction_end
#define xport_mips_wait_idle_locked payload_mips_wait_idle_locked
#define xport_mips_write_locked payload_mips_write_locked
#define xport_mips_read_locked payload_mips_read_locked
#define xport_mips_write payload_mips_write
#define xport_mips_read payload_mips_read
#define xport_mips_read_ex payload_mips_read_ex
#define xport_mem_base payload_dma_memory
#include "cnc-audio-board-config.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "../../arch/arm/mach-celestial/include/mach/mux.h"
#include "cnc-xport-header.h"
#include "../../drivers/celestial/xport/xport_dma1800.h"
#include "../../drivers/celestial/xport/xport_mips1800.h"
#define DMA_SNAPSHOT_BYTES (MIPS_EXTERNAL_BASE_ADDR - XPORT_MEM_BASE)

void __iomem *payload_dma_memory;
static struct platform_device *firmware_device;
struct dma_context {
	u8 *memory, *reference;
	u8 payload[8192];
	void __user *user;
	u32 registers[0x20000 / 4];
	u32 firmware_outputs[XPORT_AV_CHNL_NUM * 2 + MAX_FILTER_NUM];
	u32 firmware_input_types[XPORT_MAX_CHL_NUM];
	bool mips_pending;
	unsigned int mips_posted, mips_stalled_command;
	unsigned int copies, fail_copy, doorbells;
	int copy_error;
	bool bad_access, monitor_list, monitor_direct, publication_bad;
	size_t expected_bytes;
	wait_queue_head_t queue;
	bool hold_copy;
	struct completion copy_held, copy_release;
	struct mm_struct *worker_mm;
	int mips_ack_error;
	unsigned int firmware_requests, firmware_releases, firmware_uploads;
	const char *failed_firmware;
	bool hold_firmware;
	struct completion firmware_held, firmware_release;
};
static struct dma_context *model;

static u32 dma_readl(int address)
{
	u32 offset = (u32)address & 0xfffff;

	if (offset >= sizeof(model->registers) || offset % 4) {
		model->bad_access = true;
		return 0;
	}
	if ((u32)address == MIPS_CMD_REQ && model->mips_pending && !model->mips_ack_error &&
	    model->mips_posted != model->mips_stalled_command) {
		u32 command = model->registers[offset / 4] & ~(BIT(31) | BIT(30));
		u32 value = model->registers[(MIPS_CMD_DATA & 0xfffff) / 4];
		unsigned int channel = command >> 8;

		if (model->registers[offset / 4] & BIT(30)) {
			if (!(command & 0xff) && channel < ARRAY_SIZE(model->firmware_outputs))
				model->firmware_outputs[channel] = value;
			if ((command & 0xff) == MIPS_INCHL_TYPE && channel < XPORT_MAX_CHL_NUM)
				model->firmware_input_types[channel] = value;
		} else {
			model->registers[(MIPS_CMD_DATA & 0xfffff) / 4] =
				!(command & 0xff) && channel < ARRAY_SIZE(model->firmware_outputs) ?
				model->firmware_outputs[channel] : 0;
		}
		model->registers[offset / 4] &= ~BIT(31);
		model->mips_pending = false;
	}
	return model->registers[offset / 4];
}

static void dma_writel(int address, int value)
{
	u32 offset = (u32)address & 0xfffff;
	unsigned int i;

	if (offset >= sizeof(model->registers) || offset % 4) {
		model->bad_access = true;
		return;
	}
	if ((u32)address == DMA_INPUT0_HEAD_ADDR || (u32)address == XPORT_CHL_DMA_WP_ADDR(0) ||
	    (u32)address == XPORT_CHL_DMA_WP_ADDR(1))
		model->doorbells++;
	if (model->monitor_list && (u32)address == DMA_INPUT0_HEAD_ADDR) {
		u32 base = ((u32)value & ~BIT(31)) - XPORT_MEM_BASE;

		if (base + DMA0_MAX_BLOCK_NUM * sizeof(DMA_LIST_NODE) > DMA_SNAPSHOT_BYTES) {
			model->publication_bad = true;
			return;
		}
		for (i = 0; i < DMA0_MAX_BLOCK_NUM; i++) {
			u8 *node = model->memory + base + i * sizeof(DMA_LIST_NODE);
			u32 payload = get_unaligned_be32(node), bytes = get_unaligned_be32(node + 4);

			if (payload < XPORT_MEM_BASE || payload - XPORT_MEM_BASE + bytes > DMA_SNAPSHOT_BYTES ||
			    bytes != 188 || memcmp(model->memory + payload - XPORT_MEM_BASE, model->payload, 188) ||
			    get_unaligned_be32(node + 12) != (i + 1 < DMA0_MAX_BLOCK_NUM))
				model->publication_bad = true;
		}
	}
	if (model->monitor_direct && (u32)address == XPORT_CHL_DMA_WP_ADDR(0)) {
		size_t total = 0;

		for (i = 0; i < ((u32)value & 0xfff); i++) {
			u8 *unit = model->memory + i * 512;
			u32 bytes = get_unaligned_be32(unit + 4);

			if (!bytes || bytes > 504 || total + bytes > sizeof(model->payload)) {
				model->publication_bad = true;
				break;
			}
			if (get_unaligned_le32(unit) || memcmp(unit + 8, model->payload + total, bytes))
				model->publication_bad = true;
			total += bytes;
		}
		if (total != model->expected_bytes)
			model->publication_bad = true;
	}
	model->registers[offset / 4] = value;
	if ((u32)address == MIPS_CMD_REQ && (value & BIT(31))) {
		model->mips_posted++;
		model->mips_pending = true;
	}
	if ((u32)address == MIPS_FW_EN && !value) {
		/* Synthetic firmware restart/ACK state, not MCU instruction execution. */
		memset(model->firmware_outputs, 0, sizeof(model->firmware_outputs));
		memset(model->firmware_input_types, 0, sizeof(model->firmware_input_types));
		model->registers[(MIPS_CMD_REQ & 0xfffff) / 4] = 0;
		model->mips_pending = false;
	}
	if ((u32)address == MIPS_FW_EN && value == 1)
		model->firmware_uploads++;
}

static void *dma_memdup_user(const void __user *from, size_t bytes)
{
	model->copies++;
	if (READ_ONCE(model->hold_copy)) {
		complete(&model->copy_held);
		wait_for_completion(&model->copy_release);
	}
	if (model->fail_copy == model->copies)
		return ERR_PTR(model->copy_error);
	return memdup_user(from, bytes);
}

static int dma_request_firmware(const struct firmware **firmware, const char *name, struct device *device)
{
	int ret;

	model->firmware_requests++;
	if (model->failed_firmware && !strcmp(model->failed_firmware, name))
		return -ENOENT;
	ret = request_firmware(firmware, name, device);
	if (!ret && READ_ONCE(model->hold_firmware) && !strcmp(name, "xport_fw_data.bin")) {
		complete(&model->firmware_held);
		wait_for_completion(&model->firmware_release);
	}
	return ret;
}
static void dma_release_firmware(const struct firmware *firmware)
{
	if (firmware)
		model->firmware_releases++;
	release_firmware(firmware);
}

#define xport_readl dma_readl
#define xport_writel dma_writel
#define memdup_user dma_memdup_user
#include "cnc-xport-dma-body.h"
#undef memdup_user
#include "cnc-xport-input-state.h"
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma0_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma1_wait_queue);
#include "cnc-xport-mips-body.h"
#define xport_pdev firmware_device
static void payload_filter_firmware_reset(void) {}
#define xport_filter_firmware_reset payload_filter_firmware_reset
#define request_firmware dma_request_firmware
#define release_firmware dma_release_firmware
#include "cnc-xport-firmware-body.h"
#undef request_firmware
#undef release_firmware
#include "cnc-xport-dma-write.h"
static wait_queue_head_t filter_wait_queue[MAX_FILTER_NUM];
#define xport_filter_reset control_filter_reset
static int xport_filter_reset(unsigned int filter) { return 0; }
static int dma_pinmux(XPORT_MODE mode) { return 0; }
#define pinmux_set_xportmode dma_pinmux
#include "cnc-xport-dma-control.h"
#include "dma-scenarios.h"

static void free_dma_memory(void *memory) { vfree(memory); }

static void reset_dma_model(void)
{
	memset(model->memory, 0xa5, DMA_SNAPSHOT_BYTES + 64);
	memset(model->registers, 0, sizeof(model->registers));
	memset(model->firmware_outputs, 0, sizeof(model->firmware_outputs));
	memset(model->firmware_input_types, 0, sizeof(model->firmware_input_types));
	model->mips_pending = false;
	model->mips_posted = 0;
	model->mips_stalled_command = 0;
	model->firmware_requests = model->firmware_releases = model->firmware_uploads = 0;
	model->failed_firmware = NULL;
	model->hold_firmware = false;
	memset(xport_dma, 0, sizeof(xport_dma));
	memset(dir_dma, 0, sizeof(dir_dma));
	model->copies = model->fail_copy = model->doorbells = 0;
	model->monitor_list = model->monitor_direct = model->publication_bad = false;
	model->bad_access = false;
	model->hold_copy = false;
	model->mips_ack_error = 0;
	memset(xport_input_generation, 0, sizeof(xport_input_generation));
	memset(xport_input_faulted, 0, sizeof(xport_input_faulted));
	memset(xport_input_type, 0, sizeof(xport_input_type));
	xport_input_packet_size[0] = xport_input_packet_size[1] = 188;
	xport_fw_loaded = xport_fw_ready = true;
	bitmap_zero(xport_filter_opened, MAX_FILTER_NUM);
	xport_dma_init();
}

static int dma_case_init(struct kunit *test)
{
	unsigned long address;
	unsigned int i;
	int ret;

	model = kunit_kzalloc(test, sizeof(*model), GFP_KERNEL);
	if (!model)
		return -ENOMEM;
	test->priv = model;
	model->memory = vzalloc(DMA_SNAPSHOT_BYTES + 64);
	if (!model->memory)
		return -ENOMEM;
	ret = kunit_add_action_or_reset(test, free_dma_memory, model->memory);
	if (ret)
		return ret;
	model->reference = vzalloc(DMA_SNAPSHOT_BYTES + 64);
	if (!model->reference)
		return -ENOMEM;
	ret = kunit_add_action_or_reset(test, free_dma_memory, model->reference);
	if (ret)
		return ret;
	payload_dma_memory = (void __iomem *)model->memory;
	init_waitqueue_head(&model->queue);
	init_completion(&model->copy_held);
	init_completion(&model->copy_release);
	init_completion(&model->firmware_held);
	init_completion(&model->firmware_release);
	address = kunit_vm_mmap(test, NULL, 0, sizeof(model->payload), PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!address || IS_ERR_VALUE(address))
		return -ENOMEM;
	model->user = (void __user *)address;
	for (i = 0; i < sizeof(model->payload); i++)
		model->payload[i] = i * 29 + 11;
	if (copy_to_user(model->user, model->payload, sizeof(model->payload)))
		return -EFAULT;
	reset_dma_model();
	return 0;
}

static int dma_suite_init(struct kunit_suite *suite)
{
	firmware_device = platform_device_register_simple("cnc-dma-kunit", 0, NULL, 0);
	return PTR_ERR_OR_ZERO(firmware_device);
}
static void dma_suite_exit(struct kunit_suite *suite) { platform_device_unregister(firmware_device); }

static void direct_ring(void)
{
	dma_writel(IN_CHL_CFG_ADDR(0), (3U << 29) | IN_CHL_CFG_DEF(0));
	dma_writel(IN_CHL_BASE_ADDR(0), IN_CHL_BASE_DEF(0) >> 3);
	dma_writel(XPORT_CHL_DMA_WP_ADDR(0), 0);
	dma_writel(IN_CHL_RP_ADDR(0), 0);
	model->doorbells = 0;
}

static void oracle_words(u32 *words, unsigned int id, int result)
{
	u32 data[] = { DMA_ORACLE_MAGIC, id, result, sizeof(DMA_LIST_NODE),
		offsetof(DMA_LIST_NODE, buf_addr), offsetof(DMA_LIST_NODE, data_size),
		offsetof(DMA_LIST_NODE, next_addr), offsetof(DMA_LIST_NODE, next_valid),
		xport_readl(XPORT_CHL_DMA_WP_ADDR(0)), xport_readl(XPORT_CHL_DMA_WP_ADDR(1)),
		xport_readl(DMA_INPUT0_HEAD_ADDR), xport_dma[0].cur_index,
		xport_dma[0].dma_list[0].next_index, xport_dma[0].dma_list[1].next_index,
		xport_dma[0].dma_list[0].cur_index, xport_dma[0].dma_list[1].cur_index,
		xport_dma[0].dma_list[0].block_size_sum, xport_dma[0].dma_list[1].block_size_sum,
		DMA_SNAPSHOT_BYTES, 0 };

	memcpy(words, data, sizeof(data));
}

static void arm_sdk_snapshots_match_actual_dma_payloads_and_descriptors(struct kunit *test)
{
	unsigned int id, i;

	for (id = 0; id < ARRAY_SIZE(dma_scenarios); id++) {
		const struct firmware *oracle;
		char name[64];
		u32 actual[DMA_ORACLE_WORDS], expected[DMA_ORACLE_WORDS];
		int result;

		reset_dma_model();
		for (i = 0; i < sizeof(model->payload); i++)
			model->payload[i] = i * 29 + id * 17 + 11;
		KUNIT_ASSERT_EQ(test, copy_to_user(model->user, model->payload, sizeof(model->payload)), 0UL);
		snprintf(name, sizeof(name), "cnc-xport-dma/%02u.bin", id);
		KUNIT_ASSERT_EQ(test, request_firmware(&oracle, name, &firmware_device->dev), 0);
		if (oracle->size != sizeof(expected) + DMA_SNAPSHOT_BYTES) {
			release_firmware(oracle);
			KUNIT_FAIL(test, "Bad ARM oracle size for case %u", id);
			return;
		}
		for (i = 0; i < ARRAY_SIZE(expected); i++)
			expected[i] = get_unaligned_le32(oracle->data + i * 4);
		memcpy(model->reference, oracle->data + sizeof(expected), DMA_SNAPSHOT_BYTES);
		release_firmware(oracle);
		result = run_dma_scenario(&dma_scenarios[id], model->user);
		oracle_words(actual, id, result);
		KUNIT_EXPECT_MEMEQ_MSG(test, actual, expected, sizeof(actual), "ARM SDK scenario %u metadata", id);
		KUNIT_EXPECT_EQ_MSG(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0,
			"ARM SDK scenario %u memory", id);
		for (i = DMA_SNAPSHOT_BYTES; i < DMA_SNAPSHOT_BYTES + 64; i++)
			KUNIT_EXPECT_EQ(test, model->memory[i], (u8)0xa5);
		KUNIT_EXPECT_FALSE(test, model->bad_access);
	}
}

static void failed_usercopy_and_allocation_never_publish_data(struct kunit *test)
{
	unsigned int direct, allocation;

	for (direct = 0; direct < 2; direct++) {
		for (allocation = 0; allocation < 2; allocation++) {
			struct semaphore *lock;
			const char __user *from = allocation ? model->user : NULL;
			int expected = allocation ? -ENOMEM : -EFAULT;

			reset_dma_model();
			if (direct)
				direct_ring();
			memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
			model->fail_copy = allocation;
			model->copy_error = -ENOMEM;
			KUNIT_EXPECT_EQ(test, direct ? xport_dma_direct_write(from, 188, 0, 188) :
				xport_dma_write(from, 188, 0, 188), expected);
			KUNIT_EXPECT_EQ(test, model->doorbells, 0U);
			KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0);
			KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[0].next_index, 0U);
			lock = direct ? &dir_dma[0].dir_sem : &xport_dma[0].dma_sem;
			KUNIT_ASSERT_EQ(test, down_trylock(lock), 0);
			up(lock);
		}
	}
}

static void partial_direct_fault_commits_only_the_completed_unit(struct kunit *test)
{
	unsigned int i;

	direct_ring();
	model->fail_copy = 2;
	model->copy_error = -EFAULT;
	model->monitor_direct = true;
	model->expected_bytes = 376;
	KUNIT_EXPECT_EQ(test, xport_dma_direct_write(model->user, 940, 0, 188), 376);
	KUNIT_EXPECT_EQ(test, dma_readl(XPORT_CHL_DMA_WP_ADDR(0)), 1U);
	KUNIT_EXPECT_EQ(test, get_unaligned_be32(model->memory + 4), 376U);
	KUNIT_EXPECT_MEMEQ(test, model->memory + 8, model->payload, 376);
	for (i = 512; i < 1024; i++)
		KUNIT_EXPECT_EQ(test, model->memory[i], (u8)0xa5);
	KUNIT_EXPECT_EQ(test, model->doorbells, 1U);
	KUNIT_EXPECT_FALSE(test, model->publication_bad);
}

static void invalid_direct_geometry_cannot_write_outside_its_ring(struct kunit *test)
{
	unsigned int bad;

	for (bad = 0; bad < 6; bad++) {
		reset_dma_model();
		direct_ring();
		switch (bad) {
		case 0: dma_writel(IN_CHL_CFG_ADDR(0), 3U << 29); break;
		case 1: dma_writel(IN_CHL_CFG_ADDR(0), (3U << 29) | (4095 << 8) | 255); break;
		case 2: dma_writel(IN_CHL_BASE_ADDR(0), (XPORT_MEM_BASE + 0x100000) >> 3); break;
		case 3: dma_writel(XPORT_CHL_DMA_WP_ADDR(0), 256); break;
		case 4: dma_writel(IN_CHL_RP_ADDR(0), 256); break;
		case 5: dma_writel(IN_CHL_CFG_ADDR(0), (3U << 29) | (256 << 8) | 8); break;
		}
		model->doorbells = 0;
		memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES + 64);
		KUNIT_EXPECT_EQ_MSG(test, xport_dma_direct_write(model->user, 188, 0, 188), -EIO, "geometry %u", bad);
		KUNIT_EXPECT_EQ(test, model->doorbells, 0U);
		KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES + 64), 0);
	}
	KUNIT_EXPECT_EQ(test, xport_dma_direct_write(model->user, 188, 2, 188), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_dma_direct_write(model->user, 187, 0, 188), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_dma_direct_write(model->user, 188, 0, 0), -EINVAL);
}

static void invalid_list_metadata_and_bus_addresses_are_rejected(struct kunit *test)
{
	unsigned int bad;

	for (bad = 0; bad < 5; bad++) {
		reset_dma_model();
		switch (bad) {
		case 0: xport_dma[0].cur_index = 2; break;
		case 1: xport_dma[0].dma_list[0].next_index = 17; break;
		case 2: xport_dma[0].dma_list[0].max_block_size = 0; break;
		case 3: iowrite32be(0xffffffff, &xport_dma[0].dma_list[0].head_node[0].buf_addr); break;
		case 4: iowrite32be(0xffffffff, &xport_dma[0].dma_list[0].head_node[0].next_addr); break;
		}
		memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES + 64);
		KUNIT_EXPECT_EQ_MSG(test, xport_dma_write(model->user, 188, 0, 188), -EIO, "list state %u", bad);
		KUNIT_EXPECT_EQ(test, model->doorbells, 0U);
		KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES + 64), 0);
	}
	KUNIT_EXPECT_EQ(test, xport_dma_write(model->user, 188, 2, 188), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_dma_set(2), -EINVAL);
}

static void large_frontend_write_splits_packets_using_actual_dma_helpers(struct kunit *test)
{
	XPORT_DEV device = { .dev_minor = XPORT_MINOR_CHL(0), .packet_size = 188,
		.stream_type = XPORT_INPUT_TS_TYPE, .irq_wait_queue_ptr = &model->queue };
	struct file file = { .private_data = &device, .f_flags = O_NONBLOCK };
	loff_t offset = 0;
	DMA_LIST_NODE __iomem *nodes = xport_dma[0].dma_list[0].head_node;

	dma_writel(XPORT_CFG_ADDR0, 1);
	dma_writel(IN_CHL_CFG_ADDR(0), (2U << 29) | IN_CHL_CFG_DEF(0));
	KUNIT_EXPECT_EQ(test, xport_write(&file, model->user, 3760, &offset), (ssize_t)3760);
	KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[0].next_index, 2U);
	KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[0].block_size_sum, 3760U);
	KUNIT_EXPECT_EQ(test, ioread32be(&nodes[0].data_size), 1880U);
	KUNIT_EXPECT_EQ(test, ioread32be(&nodes[1].data_size), 1880U);
	KUNIT_EXPECT_EQ(test, ioread32be(&nodes[0].next_valid), 1U);
	KUNIT_EXPECT_EQ(test, ioread32be(&nodes[1].next_valid), 0U);
	KUNIT_EXPECT_MEMEQ(test, model->memory + DMA0_BUF0_BASE_ADDR - XPORT_MEM_BASE, model->payload, 1880);
	KUNIT_EXPECT_MEMEQ(test, model->memory + DMA0_BUF0_BASE_ADDR - XPORT_MEM_BASE + DMA0_MAX_BLOCK_SIZE,
		model->payload + 1880, 1880);
	reset_dma_model();
	dma_writel(XPORT_CFG_ADDR0, 1);
	dma_writel(IN_CHL_CFG_ADDR(0), (2U << 29) | IN_CHL_CFG_DEF(0));
	model->fail_copy = 2;
	model->copy_error = -ENOMEM;
	KUNIT_EXPECT_EQ(test, xport_write(&file, model->user, 3760, &offset), (ssize_t)1880);
	KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[0].next_index, 1U);
	KUNIT_EXPECT_EQ(test, ioread32be(&nodes[0].next_valid), 0U);
	KUNIT_EXPECT_EQ(test, ioread32be(&nodes[1].data_size), 0U);
}

static void corrupted_chain_is_rejected_before_hardware_publication(struct kunit *test)
{
	unsigned int bad;

	for (bad = 0; bad < 4; bad++) {
		DMA_LIST_NODE __iomem *node;

		reset_dma_model();
		KUNIT_ASSERT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188);
		node = xport_dma[0].dma_list[0].head_node;
		switch (bad) {
		case 0: iowrite32be(0xffffffff, &node->buf_addr); break;
		case 1: iowrite32be(0xffffffff, &node->next_addr); break;
		case 2: iowrite32be(2049, &node->data_size); break;
		case 3: iowrite32be(1, &node->next_valid); break;
		}
		KUNIT_EXPECT_EQ(test, xport_dma_set(0), -EIO);
		KUNIT_EXPECT_EQ(test, model->doorbells, 0U);
		KUNIT_EXPECT_EQ(test, xport_dma[0].cur_index, 0U);
	}
}

static void busy_engine_preserves_lists_and_rotates_after_completion(struct kunit *test)
{
	unsigned int copies;

	KUNIT_ASSERT_EQ(test, run_dma_scenario(&dma_scenarios[7], model->user), 0);
	memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
	copies = model->copies;
	KUNIT_EXPECT_EQ(test, xport_dma_write(model->user, 188, 1, 188), 0);
	KUNIT_EXPECT_EQ(test, model->copies, copies);
	KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0);
	dma_writel(DMA_INPUT0_HEAD_ADDR, 0); /* Simulated completion of list zero. */
	KUNIT_EXPECT_EQ(test, xport_dma_write(model->user, 188, 1, 188), 188);
	KUNIT_EXPECT_EQ(test, dma_readl(DMA_INPUT0_HEAD_ADDR), (u32)(DMA0_LIST1_HEAD_ADDR | BIT(31)));
	KUNIT_EXPECT_EQ(test, xport_dma[0].cur_index, 0U);
	KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[0].next_index, 1U);
}

static void doorbells_observe_complete_payloads_and_descriptor_links(struct kunit *test)
{
	unsigned int i;

	for (i = 0; i < DMA0_MAX_BLOCK_NUM; i++)
		KUNIT_ASSERT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188);
	model->monitor_list = true;
	KUNIT_ASSERT_EQ(test, xport_dma_set(0), 0);
	KUNIT_EXPECT_FALSE(test, model->publication_bad);
	reset_dma_model();
	direct_ring();
	model->monitor_direct = true;
	model->expected_bytes = 940;
	KUNIT_EXPECT_EQ(test, xport_dma_direct_write(model->user, 940, 0, 188), 940);
	KUNIT_EXPECT_FALSE(test, model->publication_bad);
}

static DMA_LIST_NODE __iomem *external_node(unsigned int list, unsigned int slot)
{
	return &xport_dma[0].dma_list[list].head_node[slot];
}

static u32 external_request(unsigned int list)
{
	DMA_LIST_NODE __iomem *node = external_node(list, 0);

	iowrite32be(188, &node->data_size);
	iowrite32be(0, &node->next_addr); /* SDK ignores this on a terminal node. */
	iowrite32be(0, &node->next_valid);
	return xport_list_address(list);
}

static void reset_preserves_active_lists_and_clears_idle_accounting(struct kunit *test)
{
	unsigned int bells;

	KUNIT_ASSERT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188);
	KUNIT_ASSERT_EQ(test, xport_dma_enable(0), 1);
	KUNIT_ASSERT_EQ(test, xport_dma_write(model->user, 376, 1, 188), 376);
	memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
	bells = model->doorbells;
	KUNIT_EXPECT_EQ(test, xport_dma_reset(0), -EBUSY);
	KUNIT_EXPECT_EQ(test, model->doorbells, bells);
	KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0);
	KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[0].block_size_sum, 188U);
	KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[1].block_size_sum, 376U);
	dma_writel(DMA_INPUT0_HEAD_ADDR, 0);
	KUNIT_ASSERT_EQ(test, xport_dma_reset(0), 0);
	for (unsigned int i = 0; i < 2; i++) {
		KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[i].next_index, 0U);
		KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[i].block_size_sum, 0U);
	}
	KUNIT_EXPECT_EQ(test, xport_dma_reset(1), -EINVAL);
}

static void enable_requires_a_real_list_and_does_not_restart_active_dma(struct kunit *test)
{
	unsigned int bells;

	KUNIT_EXPECT_EQ(test, xport_dma_enable(0), -EAGAIN);
	KUNIT_EXPECT_EQ(test, model->doorbells, 0U);
	KUNIT_EXPECT_EQ(test, xport_dma_enable(1), -EINVAL);
	KUNIT_ASSERT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188);
	KUNIT_ASSERT_EQ(test, xport_dma_enable(0), 1);
	KUNIT_EXPECT_EQ(test, dma_readl(DMA_INPUT0_HEAD_ADDR), (u32)(DMA0_LIST0_HEAD_ADDR | BIT(31)));
	KUNIT_EXPECT_EQ(test, xport_dma[0].cur_index, 1U);
	bells = model->doorbells;
	KUNIT_EXPECT_EQ(test, xport_dma_enable(0), 1);
	KUNIT_EXPECT_EQ(test, model->doorbells, bells);
}

static void userspace_stage_start_completion_and_kernel_handoff(struct kunit *test)
{
	u32 head = external_request(0);

	KUNIT_ASSERT_EQ(test, xport_hw_write(DMA_INPUT0_HEAD_ADDR | BIT(30), head), 0);
	KUNIT_EXPECT_EQ(test, xport_dma_write(model->user, 188, 0, 188), -EBUSY);
	KUNIT_EXPECT_EQ(test, xport_dma_set(0), -EBUSY);
	KUNIT_EXPECT_EQ(test, xport_dma_input_check(0), -EBUSY);
	KUNIT_ASSERT_EQ(test, xport_dma_enable(0), 1);
	KUNIT_EXPECT_EQ(test, dma_readl(DMA_INPUT0_HEAD_ADDR), head | BIT(31));
	dma_writel(DMA_INPUT0_HEAD_ADDR, 0);
	KUNIT_EXPECT_EQ(test, xport_dma_enable(0), -EAGAIN);
	KUNIT_EXPECT_EQ(test, xport_dma_write(model->user, 188, 0, 188), -EBUSY);
	KUNIT_ASSERT_EQ(test, xport_dma_reset(0), 0);
	KUNIT_EXPECT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188);
	KUNIT_EXPECT_EQ(test, xport_dma_arm(external_request(1)), -EBUSY);
	KUNIT_ASSERT_EQ(test, xport_dma_reset(0), 0);
	KUNIT_ASSERT_EQ(test, xport_dma_arm(external_request(1)), 0);
	KUNIT_ASSERT_EQ(test, xport_dma_reset(0), 0); /* Unstarted staged list can be cancelled. */
	KUNIT_EXPECT_EQ(test, dma_readl(DMA_INPUT0_HEAD_ADDR), 0U);
	KUNIT_EXPECT_FALSE(test, xport_external_lists);
}

static void external_chains_allow_sdk_roots_order_and_terminal_addresses(struct kunit *test)
{
	const unsigned int slots[] = { 7, 3, 12 };

	for (unsigned int list = 0; list < 2; list++) {
		reset_dma_model();
		for (unsigned int i = 0; i < ARRAY_SIZE(slots); i++) {
			DMA_LIST_NODE __iomem *node = external_node(list, slots[i]);
			bool next = i + 1 < ARRAY_SIZE(slots);

			iowrite32be(xport_list_buffer(list) + 101 + i * 300, &node->buf_addr);
			iowrite32be(188, &node->data_size);
			iowrite32be(next ? xport_list_address(list) + slots[i + 1] * 16 : 0, &node->next_addr);
			iowrite32be(next, &node->next_valid);
		}
		KUNIT_EXPECT_EQ(test, xport_dma_arm((xport_list_address(list) + slots[0] * 16) | BIT(31)), 0);
		KUNIT_EXPECT_EQ(test, model->doorbells, 1U);
	}
}

static void invalid_external_requests_never_publish_or_change_ownership(struct kunit *test)
{
	for (unsigned int scenario = 0; scenario < 13; scenario++) {
		DMA_LIST_NODE __iomem *node;
		u32 head;

		reset_dma_model();
		head = external_request(0) | BIT(31);
		node = external_node(0, 0);
		switch (scenario) {
		case 0: head = BIT(31); break;
		case 1: head++; break;
		case 2: head += DMA0_MAX_BLOCK_NUM * sizeof(*node); break;
		case 3: iowrite32be(DMA0_BUF0_BASE_ADDR - 1, &node->buf_addr); break;
		case 4: iowrite32be(DMA0_BUF1_BASE_ADDR, &node->buf_addr); break;
		case 5: iowrite32be(DMA0_BUF1_BASE_ADDR - 100, &node->buf_addr); break;
		case 6: iowrite32be(0, &node->data_size); break;
		case 7: iowrite32be(DMA0_MAX_BLOCK_SIZE + 1, &node->data_size); break;
		case 8: iowrite32be(2, &node->next_valid); break;
		case 9: iowrite32be(1, &node->next_valid); iowrite32be(DMA0_LIST0_HEAD_ADDR, &node->next_addr); break;
		case 10: iowrite32be(1, &node->next_valid); iowrite32be(DMA0_LIST1_HEAD_ADDR, &node->next_addr); break;
		case 11: iowrite32be(1, &node->next_valid); iowrite32be(DMA0_LIST0_HEAD_ADDR + 1, &node->next_addr); break;
		case 12: head = 0xffffffff; break;
		}
		memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
		KUNIT_EXPECT_EQ_MSG(test, xport_dma_arm(head), -EINVAL, "scenario %u", scenario);
		KUNIT_EXPECT_EQ(test, model->doorbells, 0U);
		KUNIT_EXPECT_FALSE(test, xport_external_lists);
		KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0);
	}
	KUNIT_EXPECT_EQ(test, xport_hw_write(DMA_INPUT1_HEAD_ADDR, 0), -EINVAL);
}

static void active_external_dma_rejects_reset_abort_and_second_start(struct kunit *test)
{
	u32 head = external_request(0) | BIT(31);
	unsigned int bells;

	KUNIT_ASSERT_EQ(test, xport_dma_arm(head), 0);
	memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
	bells = model->doorbells;
	KUNIT_EXPECT_EQ(test, xport_dma_arm(external_request(1) | BIT(31)), -EBUSY);
	/* Rebuild the snapshot after the simulated userspace prepared list one. */
	memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
	KUNIT_EXPECT_EQ(test, xport_dma_arm(0), -EBUSY);
	KUNIT_EXPECT_EQ(test, xport_dma_reset(0), -EBUSY);
	KUNIT_EXPECT_EQ(test, dma_readl(DMA_INPUT0_HEAD_ADDR), head);
	KUNIT_EXPECT_EQ(test, model->doorbells, bells);
	KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0);
}

struct channel_file { struct inode inode; struct file file; };
static void close_channel_file(void *argument)
{
	struct channel_file *channel = argument;

	if (channel->file.private_data)
		xport_release(&channel->inode, &channel->file);
}

static struct channel_file *channel_file(struct kunit *test, unsigned int channel)
{
	struct channel_file *file = kunit_kzalloc(test, sizeof(*file), GFP_KERNEL);

	if (!file)
		return NULL;
	file->inode.i_rdev = MKDEV(0, XPORT_MINOR_CHL(channel));
	if (kunit_add_action_or_reset(test, close_channel_file, file))
		return NULL;
	return file;
}

static void channel_open_close_preserves_other_input_and_retired_dma(struct kunit *test)
{
	struct channel_file *first = channel_file(test, 0), *second = channel_file(test, 1);
	struct channel_file *duplicate = channel_file(test, 0);
	unsigned int bells;

	KUNIT_ASSERT_NOT_NULL(test, first);
	KUNIT_ASSERT_NOT_NULL(test, second);
	KUNIT_ASSERT_NOT_NULL(test, duplicate);
	KUNIT_ASSERT_EQ(test, xport_open(&first->inode, &first->file), 0);
	KUNIT_ASSERT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188);
	bells = model->doorbells;
	KUNIT_EXPECT_EQ(test, xport_open(&duplicate->inode, &duplicate->file), -EBUSY);
	KUNIT_EXPECT_EQ(test, model->doorbells, bells);
	KUNIT_ASSERT_EQ(test, xport_open(&second->inode, &second->file), 0);
	KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[0].next_index, 1U);
	KUNIT_EXPECT_EQ(test, xport_dma[0].dma_list[0].block_size_sum, 188U);
	KUNIT_ASSERT_EQ(test, xport_dma_enable(0), 1);
	memset(model->memory, 0x6b, IN_CHL_UNIT_SIZE_DEF(0) * IN_CHL_UNIT_NUM_DEF(0));
	memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
	KUNIT_ASSERT_EQ(test, xport_release(&first->inode, &first->file), 0);
	KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0);
	bells = model->doorbells;
	KUNIT_EXPECT_EQ(test, xport_open(&duplicate->inode, &duplicate->file), -EBUSY);
	KUNIT_EXPECT_EQ(test, model->doorbells, bells);
	dma_writel(DMA_INPUT0_HEAD_ADDR, 0);
	KUNIT_ASSERT_EQ(test, xport_open(&duplicate->inode, &duplicate->file), 0);
	KUNIT_EXPECT_EQ(test, model->memory[0], (u8)0);
	KUNIT_EXPECT_EQ(test, model->memory[IN_CHL_UNIT_SIZE_DEF(0) * IN_CHL_UNIT_NUM_DEF(0) - 1], (u8)0);
}

static void first_channel_open_preserves_active_dma_but_cancels_unstarted_head(struct kunit *test)
{
	struct channel_file *first = channel_file(test, 0);
	u32 head = external_request(0);
	unsigned int bells;

	KUNIT_ASSERT_NOT_NULL(test, first);
	KUNIT_ASSERT_EQ(test, xport_dma_arm(head | BIT(31)), 0);
	memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
	bells = model->doorbells;
	KUNIT_EXPECT_EQ(test, xport_open(&first->inode, &first->file), -EBUSY);
	KUNIT_EXPECT_PTR_EQ(test, first->file.private_data, NULL);
	KUNIT_EXPECT_EQ(test, xport_open_channels, 0U);
	KUNIT_EXPECT_EQ(test, model->doorbells, bells);
	KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0);
	dma_writel(DMA_INPUT0_HEAD_ADDR, 0);
	KUNIT_ASSERT_EQ(test, xport_dma_arm(head), 0);
	KUNIT_ASSERT_EQ(test, xport_open(&first->inode, &first->file), 0);
	KUNIT_EXPECT_EQ(test, dma_readl(DMA_INPUT0_HEAD_ADDR), 0U);
	KUNIT_EXPECT_FALSE(test, xport_external_lists);
	KUNIT_EXPECT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188);
}

static void enable_ioctl_propagates_errors_and_returns_actual_head(struct kunit *test)
{
	u32 head;
	XPORT_DEV device = { .dev_minor = XPORT_MINOR_FT_BASE };
	struct file file = { .private_data = &device };

	KUNIT_EXPECT_EQ(test, dma_control_ioctl(&file, XPORT_DMA_IOC_ENABLE, 0), (long)-EFAULT);
	KUNIT_EXPECT_EQ(test, dma_control_ioctl(&file, XPORT_DMA_IOC_ENABLE, (unsigned long)model->user), (long)-EAGAIN);
	KUNIT_EXPECT_EQ(test, model->doorbells, 0U);
	KUNIT_ASSERT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188);
	KUNIT_ASSERT_EQ(test, dma_control_ioctl(&file, XPORT_DMA_IOC_ENABLE, (unsigned long)model->user), 0L);
	KUNIT_ASSERT_EQ(test, copy_from_user(&head, model->user, sizeof(head)), 0UL);
	KUNIT_EXPECT_EQ(test, head, (u32)(DMA0_LIST0_HEAD_ADDR | BIT(31)));
	KUNIT_EXPECT_EQ(test, dma_control_ioctl(&file, XPORT_DMA_IOC_ENABLE, 1), (long)-EFAULT);
}

struct dma_worker {
	struct task_struct *task;
	struct completion entered, done;
	bool arm;
	unsigned int operation;
	XPORT_DEV device;
	struct file file;
	int result;
};
static int run_dma_worker(void *argument)
{
	struct dma_worker *worker = argument;
	loff_t position = 0;

	allow_signal(SIGUSR1);
	kthread_use_mm(model->worker_mm);
	complete(&worker->entered);
	if (worker->operation == 1)
		worker->result = xport_write(&worker->file, model->user, 188, &position);
	else if (worker->operation == 2)
		worker->result = dma_control_ioctl(&worker->file, XPORT_CHL_IOC_INPUT_MODE, 1);
	else if (worker->operation == 3)
		worker->result = xport_hw_write(IN_CHL_CFG_ADDR(0), (2U << 29) | IN_CHL_CFG_DEF(0));
	else if (worker->operation == 4)
		worker->result = dma_control_ioctl(&worker->file, XPORT_FW_INIT, 0);
	else if (worker->operation == 5)
		worker->result = xport_control_mips_write(MIPS_CHL_EN(0), BIT(31));
	else
		worker->result = worker->arm ? xport_dma_arm(DMA0_LIST1_HEAD_ADDR | BIT(31)) :
			xport_dma_write(model->user, 188, 0, 188);
	kthread_unuse_mm(model->worker_mm);
	complete(&worker->done);
	return 0;
}
static void stop_dma_worker(void *argument)
{
	struct dma_worker *worker = argument;

	WRITE_ONCE(model->hold_copy, false);
	complete_all(&model->copy_release);
	WRITE_ONCE(model->hold_firmware, false);
	complete_all(&model->firmware_release);
	kthread_stop(worker->task);
	put_task_struct(worker->task);
}
static void release_worker_mm(void *argument) { mmput(argument); }

static void raw_start_waits_for_kernel_writer_then_rejects_producer_overlap(struct kunit *test)
{
	struct dma_worker *workers = kunit_kcalloc(test, 2, sizeof(*workers), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, workers);
	model->worker_mm = current->mm;
	mmget(model->worker_mm);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, release_worker_mm, model->worker_mm), 0);
	external_request(1);
	WRITE_ONCE(model->hold_copy, true);
	for (unsigned int i = 0; i < 2; i++) {
		workers[i].arm = i == 1;
		init_completion(&workers[i].entered);
		init_completion(&workers[i].done);
		workers[i].task = kthread_create(run_dma_worker, &workers[i], "cnc-dma-%u", i);
		KUNIT_ASSERT_FALSE(test, IS_ERR(workers[i].task));
		get_task_struct(workers[i].task);
		KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_dma_worker, &workers[i]), 0);
		wake_up_process(workers[i].task);
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[i].entered, HZ), 0UL);
		if (!i)
			KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->copy_held, HZ), 0UL);
	}
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&workers[1].done, 1), 0UL);
	KUNIT_EXPECT_EQ(test, model->doorbells, 0U);
	complete_all(&model->copy_release);
	for (unsigned int i = 0; i < 2; i++)
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[i].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, 188);
	KUNIT_EXPECT_EQ(test, workers[1].result, -EBUSY);
	KUNIT_EXPECT_EQ(test, model->doorbells, 0U);
	KUNIT_EXPECT_FALSE(test, xport_external_lists);
}

static void start_control_worker(struct kunit *test, struct dma_worker *worker, unsigned int operation)
{
	worker->operation = operation;
	worker->device.dev_minor = XPORT_MINOR_CHL(0);
	worker->device.packet_size = 188;
	worker->device.stream_type = XPORT_INPUT_TS_TYPE;
	worker->device.irq_wait_queue_ptr = &model->queue;
	worker->file.private_data = &worker->device;
	worker->file.f_flags = O_NONBLOCK;
	init_completion(&worker->entered);
	init_completion(&worker->done);
	worker->task = kthread_create(run_dma_worker, worker, "cnc-input-control");
	KUNIT_ASSERT_FALSE(test, IS_ERR(worker->task));
	get_task_struct(worker->task);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_dma_worker, worker), 0);
	wake_up_process(worker->task);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&worker->entered, HZ), 0UL);
}

static void direct_write_excludes_native_and_raw_mode_changes_until_publication(struct kunit *test)
{
	struct dma_worker *workers = kunit_kcalloc(test, 4, sizeof(*workers), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, workers);
	model->worker_mm = current->mm;
	mmget(model->worker_mm);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, release_worker_mm, model->worker_mm), 0);
	for (unsigned int raw = 0; raw < 2; raw++) {
		struct dma_worker *writer = &workers[raw * 2], *control = writer + 1;

		reset_dma_model();
		reinit_completion(&model->copy_held);
		reinit_completion(&model->copy_release);
		direct_ring();
		dma_writel(XPORT_CFG_ADDR0, BIT(0));
		WRITE_ONCE(model->hold_copy, true);
		start_control_worker(test, writer, 1);
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->copy_held, HZ), 0UL);
		start_control_worker(test, control, raw ? 3 : 2);
		KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&control->done, 1), 0UL);
		KUNIT_EXPECT_EQ(test, (dma_readl(IN_CHL_CFG_ADDR(0)) >> 29) & 3, 3U);
		complete_all(&model->copy_release);
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&writer->done, HZ), 0UL);
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&control->done, HZ), 0UL);
		KUNIT_EXPECT_EQ(test, writer->result, 188);
		KUNIT_EXPECT_EQ(test, control->result, -EBUSY);
		KUNIT_EXPECT_EQ(test, xport_input_generation[0], 0U);
		KUNIT_EXPECT_EQ(test, dma_readl(XPORT_CHL_DMA_WP_ADDR(0)), 1U);
		KUNIT_EXPECT_EQ(test, (dma_readl(IN_CHL_CFG_ADDR(0)) >> 29) & 3, 3U);
		dma_writel(IN_CHL_RP_ADDR(0), 1); /* Firmware consumed the committed unit. */
		KUNIT_EXPECT_EQ(test, raw ? xport_hw_write(IN_CHL_CFG_ADDR(0), (2U << 29) | IN_CHL_CFG_DEF(0)) :
			(int)dma_control_ioctl(&control->file, XPORT_CHL_IOC_INPUT_MODE, 1), 0);
		KUNIT_EXPECT_EQ(test, xport_input_generation[0], 1U);
		KUNIT_EXPECT_EQ(test, (dma_readl(IN_CHL_CFG_ADDR(0)) >> 29) & 3, 2U);
	}
}

static void interrupted_input_control_wait_does_not_change_registers(struct kunit *test)
{
	struct dma_worker *workers = kunit_kcalloc(test, 2, sizeof(*workers), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, workers);
	model->worker_mm = current->mm;
	mmget(model->worker_mm);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, release_worker_mm, model->worker_mm), 0);
	direct_ring();
	dma_writel(XPORT_CFG_ADDR0, BIT(0));
	WRITE_ONCE(model->hold_copy, true);
	start_control_worker(test, &workers[0], 1);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->copy_held, HZ), 0UL);
	start_control_worker(test, &workers[1], 2);
	KUNIT_EXPECT_EQ(test, send_sig(SIGUSR1, workers[1].task, 1), 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[1].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[1].result, -ERESTARTSYS);
	KUNIT_EXPECT_EQ(test, dma_readl(XPORT_CFG_ADDR0), (u32)BIT(0));
	KUNIT_EXPECT_EQ(test, (dma_readl(IN_CHL_CFG_ADDR(0)) >> 29) & 3, 3U);
	KUNIT_EXPECT_EQ(test, xport_input_generation[0], 0U);
	complete_all(&model->copy_release);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[0].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, 188);
}

static void mode_and_clear_preserve_queued_or_active_lists_until_idle_reset(struct kunit *test)
{
	struct channel_file *channel = channel_file(test, 0);
	u32 *before = kunit_kmalloc(test, sizeof(model->registers), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, channel);
	KUNIT_ASSERT_NOT_NULL(test, before);
	KUNIT_ASSERT_EQ(test, xport_open(&channel->inode, &channel->file), 0);
	KUNIT_ASSERT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188);
	for (unsigned int submitted = 0; submitted < 2; submitted++) {
		if (submitted)
			KUNIT_ASSERT_EQ(test, xport_dma_enable(0), 1);
		memcpy(before, model->registers, sizeof(model->registers));
		memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
		KUNIT_EXPECT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_INPUT_MODE, 2), (long)-EBUSY);
		KUNIT_EXPECT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_CLEAR, 0), (long)-EBUSY);
		KUNIT_EXPECT_EQ(test, xport_hw_write(XPORT_CFG_ADDR0, 0), -EBUSY);
		KUNIT_EXPECT_EQ(test, memcmp(before, model->registers, sizeof(model->registers)), 0);
		KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0);
	}
	dma_writel(DMA_INPUT0_HEAD_ADDR, 0);
	KUNIT_ASSERT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_DMA_RESET, 0), 0L);
	KUNIT_ASSERT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_INPUT_MODE, 2), 0L);
	KUNIT_EXPECT_EQ(test, (dma_readl(IN_CHL_CFG_ADDR(0)) >> 29) & 3, 3U);
	KUNIT_EXPECT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_CLEAR, 0), 0L);
}

static void global_raw_configuration_checks_both_channels_before_mutation(struct kunit *test)
{
	u32 initial = 0x504;

	dma_writel(XPORT_CFG_ADDR0, initial);
	dma_writel(IN_CHL_CFG_ADDR(1), (3U << 29) | IN_CHL_CFG_DEF(1));
	dma_writel(XPORT_CHL_DMA_WP_ADDR(1), BIT(31));
	dma_writel(IN_CHL_RP_ADDR(1), 0); /* Equal indices, opposite phase: a full ring. */
	KUNIT_EXPECT_EQ(test, xport_hw_write(XPORT_CFG_ADDR0, 0x100), -EBUSY);
	KUNIT_EXPECT_EQ(test, dma_readl(XPORT_CFG_ADDR0), initial);
	KUNIT_EXPECT_EQ(test, xport_input_generation[0], 0U);
	KUNIT_EXPECT_EQ(test, xport_input_generation[1], 0U);
	dma_writel(IN_CHL_RP_ADDR(1), BIT(31));
	KUNIT_EXPECT_EQ(test, xport_hw_write(XPORT_CFG_ADDR0, 0x100), 0);
	KUNIT_EXPECT_EQ(test, xport_input_generation[0], 1U);
	KUNIT_EXPECT_EQ(test, xport_input_generation[1], 1U);
}

static void uncertain_format_blocks_raw_head_and_direct_commit_until_retry(struct kunit *test)
{
	struct channel_file *channel = channel_file(test, 0);
	XPORT_DEV filter = { .dev_minor = XPORT_MINOR_FT_BASE };
	struct file control = { .private_data = &filter };
	u32 type = XPORT_INPUT_TS_TYPE, head = external_request(0) | BIT(31);

	KUNIT_ASSERT_NOT_NULL(test, channel);
	KUNIT_ASSERT_EQ(test, xport_open(&channel->inode, &channel->file), 0);
	dma_writel(XPORT_CFG_ADDR0, BIT(0));
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &type, sizeof(type)), 0UL);
	model->mips_ack_error = -ETIMEDOUT;
	KUNIT_EXPECT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)model->user), (long)-ETIMEDOUT);
	KUNIT_EXPECT_EQ(test, xport_hw_write(DMA_INPUT0_HEAD_ADDR, head), -EIO);
	KUNIT_EXPECT_EQ(test, xport_hw_write(XPORT_CHL_DMA_WP_ADDR(0), 1), -EIO);
	KUNIT_EXPECT_EQ(test, dma_control_ioctl(&control, XPORT_DMA_IOC_ENABLE, (unsigned long)model->user), (long)-EIO);
	KUNIT_EXPECT_EQ(test, dma_readl(DMA_INPUT0_HEAD_ADDR), 0U);
	KUNIT_EXPECT_EQ(test, dma_readl(XPORT_CHL_DMA_WP_ADDR(0)), 0U);
	KUNIT_ASSERT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_DMA_RESET, 0), 0L);
	KUNIT_EXPECT_EQ(test, xport_hw_write(DMA_INPUT0_HEAD_ADDR, head), -EIO);
	model->mips_ack_error = 0;
	KUNIT_ASSERT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)model->user), 0L);
	KUNIT_EXPECT_EQ(test, xport_hw_write(DMA_INPUT0_HEAD_ADDR, head), 0);
}

static void mode_switch_waits_for_mcu_ring_drain_then_restarts_pointer_protocol(struct kunit *test)
{
	struct channel_file *channel = channel_file(test, 0);
	loff_t position = 0;
	u32 before;

	KUNIT_ASSERT_NOT_NULL(test, channel);
	KUNIT_ASSERT_EQ(test, xport_open(&channel->inode, &channel->file), 0);
	dma_writel(IN_CHL_CFG_ADDR(0), (2U << 29) | IN_CHL_CFG_DEF(0));
	dma_writel(IN_CHL_BASE_ADDR(0), IN_CHL_BASE_DEF(0) >> 3);
	dma_writel(XPORT_CFG_ADDR0, BIT(0));
	dma_writel(IN_CHL_WP_ADDR(0), 7);
	dma_writel(IN_CHL_RP_ADDR(0), 6);
	before = dma_readl(IN_CHL_CFG_ADDR(0));
	KUNIT_EXPECT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_INPUT_MODE, 2), (long)-EBUSY);
	KUNIT_EXPECT_EQ(test, dma_readl(IN_CHL_CFG_ADDR(0)), before);
	dma_writel(IN_CHL_RP_ADDR(0), 7); /* MCU drained the completed DMA payload. */
	KUNIT_ASSERT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_INPUT_MODE, 2), 0L);
	KUNIT_EXPECT_EQ(test, dma_readl(IN_CHL_WP_ADDR(0)), 0U);
	KUNIT_EXPECT_EQ(test, dma_readl(IN_CHL_RP_ADDR(0)), 0x40000000U);
	KUNIT_EXPECT_EQ(test, dma_readl(XPORT_CHL_DMA_WP_ADDR(0)), 0U);
	KUNIT_EXPECT_EQ(test, xport_write(&channel->file, model->user, 188, &position), (ssize_t)188);
	KUNIT_EXPECT_EQ(test, dma_readl(XPORT_CHL_DMA_WP_ADDR(0)), 1U);
}

static void firmware_init_rejects_busy_inputs_without_touching_live_firmware(struct kunit *test)
{
	u32 *before = kunit_kmalloc(test, sizeof(model->registers), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, before);
	for (unsigned int scenario = 0; scenario < 7; scenario++) {
		reset_dma_model();
		switch (scenario) {
		case 0: dma_writel(IN_CHL_CFG_ADDR(0), BIT(31) | IN_CHL_CFG_DEF(0)); break;
		case 1: dma_writel(XPORT_TUNER_EN, BIT(1)); break;
		case 2: KUNIT_ASSERT_EQ(test, xport_dma_write(model->user, 188, 0, 188), 188); break;
		case 3: KUNIT_ASSERT_EQ(test, xport_dma_arm(external_request(0) | BIT(31)), 0); break;
		case 4: dma_writel(IN_CHL_WP_ADDR(1), 7); dma_writel(IN_CHL_RP_ADDR(1), 6); break;
		case 5: direct_ring(); dma_writel(XPORT_CHL_DMA_WP_ADDR(0), BIT(31)); break;
		case 6: KUNIT_ASSERT_EQ(test, xport_dma_arm(external_request(0)), 0); break;
		}
		memcpy(before, model->registers, sizeof(model->registers));
		memcpy(model->reference, model->memory, DMA_SNAPSHOT_BYTES);
		KUNIT_EXPECT_EQ_MSG(test, xport_firmware_initialize(), -EBUSY, "scenario %u", scenario);
		KUNIT_EXPECT_EQ(test, model->firmware_requests, 0U);
		KUNIT_EXPECT_EQ(test, model->firmware_uploads, 0U);
		KUNIT_EXPECT_EQ(test, memcmp(before, model->registers, sizeof(model->registers)), 0);
		KUNIT_EXPECT_EQ(test, memcmp(model->memory, model->reference, DMA_SNAPSHOT_BYTES), 0);
		KUNIT_EXPECT_TRUE(test, xport_fw_ready);
	}
}

static void firmware_reload_checks_every_av_and_filter_output(struct kunit *test)
{
	for (unsigned int output = 0; output < ARRAY_SIZE(model->firmware_outputs); output++) {
		reset_dma_model();
		model->firmware_outputs[output] = BIT(31) | 2;
		KUNIT_EXPECT_EQ_MSG(test, xport_firmware_initialize(), -EBUSY, "output %u", output);
		KUNIT_EXPECT_EQ(test, model->mips_posted, output + 1);
		KUNIT_EXPECT_EQ(test, model->firmware_requests, 0U);
		KUNIT_EXPECT_EQ(test, model->firmware_uploads, 0U);
		KUNIT_EXPECT_EQ(test, xport_input_generation[0], 0U);
		KUNIT_EXPECT_EQ(test, xport_input_generation[1], 0U);
		KUNIT_EXPECT_TRUE(test, xport_fw_ready);
	}
}

static void firmware_reload_restores_cached_formats_and_reopen_uses_them(struct kunit *test)
{
	struct channel_file *channels[2], *reopened = channel_file(test, 0);
	const u32 types[2] = { XPORT_INPUT_M2TS_TYPE, XPORT_INPUT_TS204_TYPE };

	KUNIT_ASSERT_NOT_NULL(test, reopened);
	for (unsigned int channel = 0; channel < 2; channel++) {
		channels[channel] = channel_file(test, channel);
		KUNIT_ASSERT_NOT_NULL(test, channels[channel]);
		KUNIT_ASSERT_EQ(test, xport_open(&channels[channel]->inode, &channels[channel]->file), 0);
		KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &types[channel], sizeof(u32)), 0UL);
		KUNIT_ASSERT_EQ(test, dma_control_ioctl(&channels[channel]->file,
			XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)model->user), 0L);
	}
	KUNIT_ASSERT_EQ(test, dma_control_ioctl(&channels[0]->file, XPORT_FW_INIT, 0), 0L);
	KUNIT_EXPECT_EQ(test, model->firmware_requests, 2U);
	KUNIT_EXPECT_EQ(test, model->firmware_releases, 2U);
	KUNIT_EXPECT_EQ(test, model->firmware_uploads, 1U);
	KUNIT_EXPECT_EQ(test, model->mips_posted, 96U); /* Two types + 79 idle reads + 15 setup/types. */
	KUNIT_EXPECT_MEMEQ(test, model->firmware_input_types, types, sizeof(types));
	KUNIT_EXPECT_TRUE(test, xport_fw_ready);
	KUNIT_ASSERT_EQ(test, xport_release(&channels[0]->inode, &channels[0]->file), 0);
	KUNIT_ASSERT_EQ(test, xport_open(&reopened->inode, &reopened->file), 0);
	KUNIT_EXPECT_EQ(test, ((XPORT_DEV *)reopened->file.private_data)->stream_type, types[0]);
	KUNIT_EXPECT_EQ(test, ((XPORT_DEV *)reopened->file.private_data)->packet_size, 192U);
}

static void firmware_load_only_blocks_data_until_configuration_completes(struct kunit *test)
{
	struct channel_file *channel = channel_file(test, 0), *filter = channel_file(test, 0);
	loff_t position = 0;

	KUNIT_ASSERT_NOT_NULL(test, channel);
	KUNIT_ASSERT_NOT_NULL(test, filter);
	xport_fw_loaded = xport_fw_ready = false;
	KUNIT_EXPECT_EQ(test, xport_config_buf(), -EPIPE);
	KUNIT_ASSERT_EQ(test, xport_open(&channel->inode, &channel->file), 0);
	KUNIT_ASSERT_EQ(test, xport_load_firmware(), 0);
	dma_writel(IN_CHL_CFG_ADDR(0), IN_CHL_CFG_DEF(0)); /* Platform hardware-init baseline. */
	KUNIT_EXPECT_TRUE(test, xport_fw_loaded);
	KUNIT_EXPECT_FALSE(test, xport_fw_ready);
	KUNIT_EXPECT_EQ(test, model->mips_posted, 0U);
	KUNIT_EXPECT_EQ(test, xport_write(&channel->file, model->user, 188, &position), (ssize_t)-EIO);
	KUNIT_EXPECT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_INPUT_MODE, 2), (long)-EIO);
	KUNIT_EXPECT_EQ(test, xport_hw_write(DMA_INPUT0_HEAD_ADDR, external_request(0) | BIT(31)), -EIO);
	KUNIT_EXPECT_EQ(test, xport_control_mips_write(MIPS_CHL_EN(0), BIT(31)), -EIO);
	filter->inode.i_rdev = MKDEV(0, XPORT_MINOR_FT_BASE);
	KUNIT_EXPECT_EQ(test, xport_open(&filter->inode, &filter->file), -EIO);
	KUNIT_EXPECT_PTR_EQ(test, filter->file.private_data, NULL);
	KUNIT_ASSERT_EQ(test, xport_config_buf(), 0);
	KUNIT_EXPECT_TRUE(test, xport_fw_ready);
	KUNIT_EXPECT_EQ(test, model->mips_posted, 15U);
	KUNIT_EXPECT_EQ(test, model->firmware_requests, model->firmware_releases);
	KUNIT_ASSERT_EQ(test, xport_hw_write(IN_CHL_BASE_ADDR(0), IN_CHL_BASE_DEF(0) >> 3), 0);
	KUNIT_ASSERT_EQ(test, dma_control_ioctl(&channel->file, XPORT_CHL_IOC_INPUT_MODE, 2), 0L);
	KUNIT_EXPECT_EQ(test, xport_write(&channel->file, model->user, 188, &position), (ssize_t)188);
}

static void missing_firmware_preserves_a_previously_ready_context(struct kunit *test)
{
	const char *names[] = { "xport_fw_data.bin", "xport_fw_text.bin" };

	for (unsigned int i = 0; i < ARRAY_SIZE(names); i++) {
		reset_dma_model();
		model->failed_firmware = names[i];
		xport_input_type[1] = XPORT_INPUT_TS204_TYPE;
		xport_input_packet_size[1] = 204;
		KUNIT_EXPECT_EQ(test, xport_firmware_initialize(), -ENOENT);
		KUNIT_EXPECT_EQ(test, model->firmware_requests, i + 1);
		KUNIT_EXPECT_EQ(test, model->firmware_releases, i);
		KUNIT_EXPECT_EQ(test, model->firmware_uploads, 0U);
		KUNIT_EXPECT_TRUE(test, xport_fw_ready);
		KUNIT_EXPECT_EQ(test, xport_input_type[1], (u32)XPORT_INPUT_TS204_TYPE);
		KUNIT_EXPECT_EQ(test, xport_input_packet_size[1], 204U);
		KUNIT_EXPECT_EQ(test, xport_input_generation[1], 0U);
	}
}

static void firmware_setup_and_type_timeouts_block_data_then_full_retry_recovers(struct kunit *test)
{
	struct channel_file *channel = channel_file(test, 0);
	loff_t position = 0;

	KUNIT_ASSERT_NOT_NULL(test, channel);
	KUNIT_ASSERT_EQ(test, xport_open(&channel->inode, &channel->file), 0);
	for (unsigned int stalled = 13; stalled <= 15; stalled++) {
		/* The open file remains valid; only the synthetic peripheral is reset. */
		reset_dma_model();
		xport_fw_loaded = xport_fw_ready = false;
		model->mips_stalled_command = stalled;
		KUNIT_EXPECT_EQ(test, dma_control_ioctl(&channel->file, XPORT_FW_INIT, 0), (long)-ETIMEDOUT);
		KUNIT_EXPECT_EQ(test, model->mips_posted, stalled);
		KUNIT_EXPECT_TRUE(test, xport_fw_loaded);
		KUNIT_EXPECT_FALSE(test, xport_fw_ready);
		KUNIT_EXPECT_EQ(test, xport_write(&channel->file, model->user, 188, &position), (ssize_t)-EIO);
		KUNIT_EXPECT_EQ(test, xport_control_mips_write(MIPS_CHL_EN(0), BIT(31)), -EIO);
		model->mips_stalled_command = 0;
		KUNIT_ASSERT_EQ(test, dma_control_ioctl(&channel->file, XPORT_FW_INIT, 0), 0L);
		KUNIT_EXPECT_TRUE(test, xport_fw_ready);
		KUNIT_EXPECT_EQ(test, model->firmware_uploads, 2U);
		KUNIT_EXPECT_EQ(test, model->firmware_requests, 4U);
		KUNIT_EXPECT_EQ(test, model->firmware_releases, 4U);
	}
}

static void output_status_timeout_preserves_the_running_firmware(struct kunit *test)
{
	model->mips_ack_error = -ETIMEDOUT;
	KUNIT_EXPECT_EQ(test, xport_firmware_initialize(), -ETIMEDOUT);
	KUNIT_EXPECT_EQ(test, model->firmware_requests, 0U);
	KUNIT_EXPECT_EQ(test, model->firmware_uploads, 0U);
	KUNIT_EXPECT_EQ(test, xport_input_generation[0], 0U);
	KUNIT_EXPECT_TRUE(test, xport_fw_ready);
	model->mips_ack_error = 0;
	KUNIT_EXPECT_EQ(test, xport_firmware_initialize(), 0);
	KUNIT_EXPECT_TRUE(test, xport_fw_ready);
}

static struct dma_worker *firmware_workers(struct kunit *test, unsigned int count)
{
	struct dma_worker *workers = kunit_kcalloc(test, count, sizeof(*workers), GFP_KERNEL);

	if (!workers)
		return NULL;
	model->worker_mm = current->mm;
	mmget(model->worker_mm);
	if (kunit_add_action_or_reset(test, release_worker_mm, model->worker_mm))
		return NULL;
	return workers;
}

static void firmware_reload_waits_for_direct_writer_and_preserves_its_commit(struct kunit *test)
{
	struct dma_worker *workers = firmware_workers(test, 2);

	KUNIT_ASSERT_NOT_NULL(test, workers);
	direct_ring();
	dma_writel(XPORT_CFG_ADDR0, BIT(0));
	WRITE_ONCE(model->hold_copy, true);
	start_control_worker(test, &workers[0], 1);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->copy_held, HZ), 0UL);
	start_control_worker(test, &workers[1], 4);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&workers[1].done, 1), 0UL);
	KUNIT_EXPECT_EQ(test, model->firmware_requests, 0U);
	complete_all(&model->copy_release);
	for (unsigned int i = 0; i < 2; i++)
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[i].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, 188);
	KUNIT_EXPECT_EQ(test, workers[1].result, -EBUSY);
	KUNIT_EXPECT_EQ(test, model->firmware_uploads, 0U);
	KUNIT_EXPECT_EQ(test, dma_readl(XPORT_CHL_DMA_WP_ADDR(0)), 1U);
}

static void firmware_request_excludes_writes_and_output_enable_until_ready(struct kunit *test)
{
	struct dma_worker *workers = firmware_workers(test, 3);
	u32 enabled;

	KUNIT_ASSERT_NOT_NULL(test, workers);
	direct_ring();
	dma_writel(XPORT_CFG_ADDR0, BIT(0));
	WRITE_ONCE(model->hold_firmware, true);
	start_control_worker(test, &workers[0], 4);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->firmware_held, HZ), 0UL);
	start_control_worker(test, &workers[1], 1);
	start_control_worker(test, &workers[2], 5);
	for (unsigned int i = 1; i < 3; i++)
		KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&workers[i].done, 1), 0UL);
	KUNIT_EXPECT_EQ(test, model->copies, 0U);
	KUNIT_EXPECT_EQ(test, model->firmware_uploads, 0U);
	complete_all(&model->firmware_release);
	for (unsigned int i = 0; i < 3; i++)
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[i].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, 0);
	KUNIT_EXPECT_EQ(test, workers[1].result, 188);
	KUNIT_EXPECT_EQ(test, workers[2].result, 0);
	KUNIT_EXPECT_TRUE(test, xport_fw_ready);
	KUNIT_EXPECT_EQ(test, model->firmware_requests, 2U);
	KUNIT_EXPECT_EQ(test, model->firmware_releases, 2U);
	KUNIT_ASSERT_EQ(test, xport_mips_read(MIPS_CHL_EN(0), &enabled), 0);
	KUNIT_EXPECT_EQ(test, enabled, (u32)BIT(31));
}

static void concurrent_initializers_publish_only_complete_ready_firmware(struct kunit *test)
{
	struct dma_worker *workers = firmware_workers(test, 2);

	KUNIT_ASSERT_NOT_NULL(test, workers);
	xport_fw_loaded = xport_fw_ready = false;
	WRITE_ONCE(model->hold_firmware, true);
	start_control_worker(test, &workers[0], 4);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->firmware_held, HZ), 0UL);
	start_control_worker(test, &workers[1], 4);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&workers[1].done, 1), 0UL);
	KUNIT_EXPECT_FALSE(test, xport_fw_ready);
	KUNIT_EXPECT_EQ(test, model->firmware_requests, 1U);
	WRITE_ONCE(model->hold_firmware, false);
	complete_all(&model->firmware_release);
	for (unsigned int i = 0; i < 2; i++) {
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[i].done, HZ), 0UL);
		KUNIT_EXPECT_EQ(test, workers[i].result, 0);
	}
	KUNIT_EXPECT_EQ(test, model->firmware_requests, 4U);
	KUNIT_EXPECT_EQ(test, model->firmware_releases, 4U);
	KUNIT_EXPECT_EQ(test, model->firmware_uploads, 2U);
	KUNIT_EXPECT_EQ(test, model->mips_posted, 109U);
	KUNIT_EXPECT_TRUE(test, xport_fw_ready);
}

static void interrupted_firmware_lock_wait_preserves_the_live_context(struct kunit *test)
{
	struct dma_worker *workers = firmware_workers(test, 2);

	KUNIT_ASSERT_NOT_NULL(test, workers);
	direct_ring();
	dma_writel(XPORT_CFG_ADDR0, BIT(0));
	WRITE_ONCE(model->hold_copy, true);
	start_control_worker(test, &workers[0], 1);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->copy_held, HZ), 0UL);
	start_control_worker(test, &workers[1], 4);
	KUNIT_EXPECT_EQ(test, send_sig(SIGUSR1, workers[1].task, 1), 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[1].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[1].result, -ERESTARTSYS);
	KUNIT_EXPECT_EQ(test, model->firmware_requests, 0U);
	KUNIT_EXPECT_TRUE(test, xport_fw_ready);
	complete_all(&model->copy_release);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&workers[0].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, workers[0].result, 188);
}

static void raw_mcu_format_changes_feed_reopen_reload_and_actual_write(struct kunit *test)
{
	struct channel_file *channel = channel_file(test, 0);
	loff_t position = 0;

	KUNIT_ASSERT_NOT_NULL(test, channel);
	KUNIT_ASSERT_EQ(test, xport_open(&channel->inode, &channel->file), 0);
	direct_ring();
	dma_writel(XPORT_CFG_ADDR0, BIT(0));
	KUNIT_ASSERT_EQ(test, xport_control_mips_write(MIPS_INCHL_TYPE, XPORT_INPUT_M2TS_TYPE), 0);
	KUNIT_EXPECT_EQ(test, xport_input_packet_size[0], 192U);
	KUNIT_EXPECT_EQ(test, xport_write(&channel->file, model->user, 192, &position), (ssize_t)192);
	dma_writel(IN_CHL_RP_ADDR(0), 1); /* Drain before the explicit firmware reload. */
	KUNIT_ASSERT_EQ(test, xport_firmware_initialize(), 0);
	KUNIT_EXPECT_EQ(test, model->firmware_input_types[0], (u32)XPORT_INPUT_M2TS_TYPE);
	KUNIT_EXPECT_EQ(test, dma_readl(IN_CHL_RP_ADDR(0)), 0x40000000U);
	KUNIT_EXPECT_EQ(test, dma_readl(XPORT_CHL_DMA_WP_ADDR(0)), 0U);
	KUNIT_EXPECT_EQ(test, xport_write(&channel->file, model->user, 192, &position), (ssize_t)192);
	dma_writel(IN_CHL_RP_ADDR(0), 1);
	KUNIT_ASSERT_EQ(test, xport_release(&channel->inode, &channel->file), 0);
	KUNIT_ASSERT_EQ(test, xport_open(&channel->inode, &channel->file), 0);
	KUNIT_EXPECT_EQ(test, ((XPORT_DEV *)channel->file.private_data)->packet_size, 192U);
}

static struct kunit_case dma_cases[] = {
	KUNIT_CASE(arm_sdk_snapshots_match_actual_dma_payloads_and_descriptors),
	KUNIT_CASE(failed_usercopy_and_allocation_never_publish_data),
	KUNIT_CASE(partial_direct_fault_commits_only_the_completed_unit),
	KUNIT_CASE(invalid_direct_geometry_cannot_write_outside_its_ring),
	KUNIT_CASE(invalid_list_metadata_and_bus_addresses_are_rejected),
	KUNIT_CASE(corrupted_chain_is_rejected_before_hardware_publication),
	KUNIT_CASE(large_frontend_write_splits_packets_using_actual_dma_helpers),
	KUNIT_CASE(busy_engine_preserves_lists_and_rotates_after_completion),
	KUNIT_CASE(doorbells_observe_complete_payloads_and_descriptor_links),
	KUNIT_CASE(reset_preserves_active_lists_and_clears_idle_accounting),
	KUNIT_CASE(enable_requires_a_real_list_and_does_not_restart_active_dma),
	KUNIT_CASE(userspace_stage_start_completion_and_kernel_handoff),
	KUNIT_CASE(external_chains_allow_sdk_roots_order_and_terminal_addresses),
	KUNIT_CASE(invalid_external_requests_never_publish_or_change_ownership),
	KUNIT_CASE(active_external_dma_rejects_reset_abort_and_second_start),
	KUNIT_CASE(channel_open_close_preserves_other_input_and_retired_dma),
	KUNIT_CASE(first_channel_open_preserves_active_dma_but_cancels_unstarted_head),
	KUNIT_CASE(enable_ioctl_propagates_errors_and_returns_actual_head),
	KUNIT_CASE(raw_start_waits_for_kernel_writer_then_rejects_producer_overlap),
	KUNIT_CASE(direct_write_excludes_native_and_raw_mode_changes_until_publication),
	KUNIT_CASE(interrupted_input_control_wait_does_not_change_registers),
	KUNIT_CASE(mode_and_clear_preserve_queued_or_active_lists_until_idle_reset),
	KUNIT_CASE(global_raw_configuration_checks_both_channels_before_mutation),
	KUNIT_CASE(uncertain_format_blocks_raw_head_and_direct_commit_until_retry),
	KUNIT_CASE(mode_switch_waits_for_mcu_ring_drain_then_restarts_pointer_protocol),
	KUNIT_CASE(firmware_init_rejects_busy_inputs_without_touching_live_firmware),
	KUNIT_CASE(firmware_reload_checks_every_av_and_filter_output),
	KUNIT_CASE(firmware_reload_restores_cached_formats_and_reopen_uses_them),
	KUNIT_CASE(firmware_load_only_blocks_data_until_configuration_completes),
	KUNIT_CASE(missing_firmware_preserves_a_previously_ready_context),
	KUNIT_CASE(firmware_setup_and_type_timeouts_block_data_then_full_retry_recovers),
	KUNIT_CASE(output_status_timeout_preserves_the_running_firmware),
	KUNIT_CASE(firmware_reload_waits_for_direct_writer_and_preserves_its_commit),
	KUNIT_CASE(firmware_request_excludes_writes_and_output_enable_until_ready),
	KUNIT_CASE(concurrent_initializers_publish_only_complete_ready_firmware),
	KUNIT_CASE(interrupted_firmware_lock_wait_preserves_the_live_context),
	KUNIT_CASE(raw_mcu_format_changes_feed_reopen_reload_and_actual_write),
	{}
};
static struct kunit_suite dma_suite = {
	.name = "cnc1800l-media-xport-dma",
	.suite_init = dma_suite_init,
	.suite_exit = dma_suite_exit,
	.init = dma_case_init,
	.test_cases = dma_cases,
};
kunit_test_suite(dma_suite);
MODULE_LICENSE("GPL");
