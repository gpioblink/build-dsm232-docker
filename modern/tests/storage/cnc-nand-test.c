// SPDX-License-Identifier: GPL-2.0-only
/* Complete production CNC NAND hooks/probe and actual Linux raw-NAND/MTD/BBT.
 * The register aperture and a sparse 128-MiB NAND command/data device below
 * are fixtures. ECC registers use parity derived from the vendor syndrome ordering,
 * not an electrical controller or a physical ECC-engine implementation.
 */
#include <kunit/test.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/mount.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/mtd/bbm.h>
#include <linux/mtd/rawnand.h>
#include <linux/mtd/partitions.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include "../../drivers/mtd/nand/raw/cnc1800l-ecc.h"

#include "cnc-nand-layout.h"

#define FLASH_PAGE 2048
#define FLASH_OOB 64
#define FLASH_PAGES (128 * 1024 * 1024 / FLASH_PAGE)
#define FLASH_BLOCK_PAGES 64
#define FLASH_STRIDE (FLASH_PAGE + FLASH_OOB)
#define MODEL_DATA 0xa4000000U
#define MODEL_CONTROL 0x80100000U
struct ready_clock_model {
	bool enabled;
	bool coarse;
	u64 now_us;
	u64 ready_at_us;
	unsigned int sleep_step_us;
	unsigned int ready_samples;
	unsigned int busy_us;
	unsigned int sleeps;
	unsigned int late_busy_samples;
};

struct flash_model {
	u32 registers[0x100 / 4];
	u8 aperture[16];
	u8 **pages, stage[FLASH_STRIDE], ecc_data[512];
	unsigned int command, address_count, column, row, id_offset, ecc_count;
	u8 addresses[8];
	bool ecc_armed, invalid, force_busy, status_fail, registered, invalid_id;
	int mapping_error;
	unsigned int reads, writes, programs, erases, resets, ecc_resets, ecc_samples, invalid_line;
	struct platform_device *device;
	struct vfsmount *mount;
	struct file *file;
	struct ready_clock_model ready_clock;
};
static struct flash_model *model;
static const u8 flash_id[] = { 0xec, 0xf1, 0x00, 0x95, 0x40, 0x00, 0x00, 0x00 };

static void flash_check(bool condition, unsigned int line)
{
	if (!condition) {
		model->invalid = true;
		if (!model->invalid_line) model->invalid_line = line;
	}
}
#define flash_require(condition) flash_check(!!(condition), __LINE__)
static u32 ecc_address_syndrome(unsigned int byte, unsigned int bit)
{
	static const unsigned int positions[] = {9, 11, 13, 15, 1, 3, 5, 7, 17};
	u32 value = 0;

	for (unsigned int n = 0; n < 9; n++)
		value |= BIT(positions[n] - !(byte & BIT(n)));
	for (unsigned int n = 0; n < 3; n++)
		value |= BIT(19 + n * 2 - !(bit & BIT(n)));
	return value;
}
static u32 flash_ecc(void)
{
	u32 value = 0xffffff;

	for (unsigned int i = 0; i < 512; i++)
		for (unsigned int bit = 0; bit < 8; bit++)
			if (!(model->ecc_data[i] & BIT(bit)))
				value ^= ecc_address_syndrome(i, bit);
	return value;
}
static void flash_accumulate(u8 value)
{
	if (model->ecc_armed && model->ecc_count < 512)
		model->ecc_data[model->ecc_count++] = value;
}
static void flash_decode_address(bool column)
{
	unsigned int first = column ? 2 : 0;

	flash_require(model->address_count >= first + 2);
	if (column)
		model->column = model->addresses[0] | (model->addresses[1] << 8);
	model->row = 0;
	for (unsigned int i = first; i < model->address_count; i++)
		model->row |= (u32)model->addresses[i] << (8 * (i - first));
	flash_require(model->row < FLASH_PAGES && model->column <= FLASH_STRIDE);
}
static u8 *flash_page(unsigned int row, bool allocate)
{
	if (row >= FLASH_PAGES) {
		model->invalid = true;
		return NULL;
	}
	if (allocate && !model->pages[row]) {
		model->pages[row] = kmalloc(FLASH_STRIDE, GFP_KERNEL);
		if (model->pages[row])
			memset(model->pages[row], 0xff, FLASH_STRIDE);
		else
			model->invalid = true;
	}
	return model->pages[row];
}
static void flash_command(u8 command)
{
	switch (command) {
	case NAND_CMD_RESET:
		model->resets++;
		model->row = model->column = 0;
		model->ecc_armed = false;
		break;
	case NAND_CMD_READID:
		model->id_offset = 0;
		break;
	case NAND_CMD_SEQIN:
		memset(model->stage, 0xff, sizeof(model->stage));
		break;
	case NAND_CMD_READSTART:
		flash_decode_address(true);
		break;
	case NAND_CMD_RNDOUTSTART:
		flash_require(model->address_count == 2);
		model->column = model->addresses[0] | (model->addresses[1] << 8);
		break;
	case NAND_CMD_PAGEPROG: {
		u8 *page = flash_page(model->row, true);

		if (page && !model->status_fail)
			for (unsigned int i = 0; i < FLASH_STRIDE; i++)
				page[i] &= model->stage[i];
		model->programs++;
		break;
	}
	case NAND_CMD_ERASE2:
		flash_decode_address(false);
		if (!model->status_fail)
			for (unsigned int i = round_down(model->row, FLASH_BLOCK_PAGES);
			     i < round_down(model->row, FLASH_BLOCK_PAGES) + FLASH_BLOCK_PAGES; i++) {
				kfree(model->pages[i]);
				model->pages[i] = NULL;
			}
		model->erases++;
		break;
	case NAND_CMD_READ0:
	case NAND_CMD_STATUS:
	case NAND_CMD_ERASE1:
	case NAND_CMD_RNDOUT:
	case NAND_CMD_RNDIN:
		break;
	default:
		model->invalid = true;
		break;
	}
	/* Confirm commands consume the previous address, then start a new phase. */
	if (command != NAND_CMD_READSTART && command != NAND_CMD_RNDOUTSTART &&
	    command != NAND_CMD_PAGEPROG && command != NAND_CMD_ERASE2)
		model->address_count = 0;
	model->command = command;
}
static void flash_writeb(u8 value, void __iomem *address)
{
	unsigned long offset = (unsigned long)address - (unsigned long)model->aperture;

	flash_require(model->registers[0] & BIT(9));
	if (offset == 4)
		flash_command(value);
	else if (offset == 8) {
		if (model->address_count == ARRAY_SIZE(model->addresses)) {
			model->invalid = true;
			return;
		}
		model->addresses[model->address_count++] = value;
	} else {
		model->invalid = true;
	}
}
static u8 flash_read_byte(void)
{
	u8 *page;
	u8 value;

	flash_require(model->registers[0] & BIT(9));
	if (model->command == NAND_CMD_READID) {
		unsigned int start = model->addresses[0];

		return !model->invalid_id && !start && model->id_offset < sizeof(flash_id) ? flash_id[model->id_offset++] : 0xff;
	}
	if (model->command == NAND_CMD_STATUS)
		return NAND_STATUS_READY | NAND_STATUS_WP | (model->status_fail ? NAND_STATUS_FAIL : 0);
	flash_require(model->command == NAND_CMD_READSTART || model->command == NAND_CMD_RNDOUTSTART || model->command == NAND_CMD_READ0);
	if (model->column >= FLASH_STRIDE) {
		model->invalid = true;
		return 0xff;
	}
	page = flash_page(model->row, false);
	value = page ? page[model->column] : 0xff;
	model->column++;
	flash_accumulate(value);
	return value;
}
static void flash_read_rep(const void __iomem *address, void *buffer, unsigned int count)
{
	u8 *bytes = buffer;

	flash_require(address == (void __iomem *)model->aperture);
	model->reads++;
	for (unsigned int i = 0; i < count; i++)
		bytes[i] = flash_read_byte();
}
static void flash_write_rep(void __iomem *address, const void *buffer, unsigned int count)
{
	const u8 *bytes = buffer;

	flash_require(address == (void __iomem *)model->aperture && (model->registers[0] & BIT(9)));
	if (model->command == NAND_CMD_SEQIN)
		flash_decode_address(true);
	else if (model->command == NAND_CMD_RNDIN) {
		flash_require(model->address_count == 2);
		model->column = model->addresses[0] | (model->addresses[1] << 8);
	}
	flash_require(model->command == NAND_CMD_SEQIN || model->command == NAND_CMD_RNDIN || model->command == 0x100);
	/* Further data-only operations continue the existing transfer position. */
	model->command = 0x100; /* Data streaming after SEQIN or random-column setup. */
	model->address_count = 0;
	model->writes++;
	for (unsigned int i = 0; i < count; i++) {
		if (model->column >= FLASH_STRIDE) { model->invalid = true; return; }
		model->stage[model->column++] &= bytes[i];
		flash_accumulate(bytes[i]);
	}
}
static bool flash_ready(void)
{
	struct ready_clock_model *clock = &model->ready_clock;

	if (!clock->enabled)
		return !model->force_busy;
	clock->ready_samples++;
	if (clock->now_us < clock->ready_at_us)
		return false;
	if (clock->late_busy_samples) {
		clock->late_busy_samples--;
		return false;
	}
	return true;
}

static u32 flash_readl(const void __iomem *address)
{
	unsigned long offset = (unsigned long)address - (unsigned long)model->registers;

	if (offset >= sizeof(model->registers) || offset % 4) {
		model->invalid = true;
		return 0;
	}
	if (offset == 0x30)
		return flash_ready();
	if (offset == 0x40) {
		flash_require(model->ecc_armed && model->ecc_count == 512);
		model->ecc_armed = false;
		model->ecc_samples++;
		return flash_ecc();
	}
	return model->registers[offset / 4];
}
static void flash_writel(u32 value, void __iomem *address)
{
	unsigned long offset = (unsigned long)address - (unsigned long)model->registers;

	if (offset >= sizeof(model->registers) || offset % 4) { model->invalid = true; return; }
	if (offset == 0x48) {
		flash_require(value == MODEL_DATA);
		model->ecc_count = 0;
		model->ecc_armed = true;
		model->ecc_resets++;
	}
	model->registers[offset / 4] = value;
}
static void __iomem *flash_map_data(struct platform_device *pdev, unsigned int index, struct resource **resource)
{
	if (model->mapping_error == 1) return IOMEM_ERR_PTR(-EBUSY);
	flash_require(index == 0);
	*resource = platform_get_resource(pdev, IORESOURCE_MEM, index);
	return (void __iomem *)model->aperture;
}
static void __iomem *flash_map_registers(struct platform_device *pdev, unsigned int index)
{
	if (model->mapping_error == 2) return IOMEM_ERR_PTR(-ENOMEM);
	flash_require(index == 1);
	return (void __iomem *)model->registers;
}

/* Only the wait-boundary cases set an artificial clock. Keep native Linux
 * timing for the rest of the storage suite, including the stuck busy case.
 */
static ktime_t flash_ktime_get(void)
{
	struct ready_clock_model *clock = &model->ready_clock;

	return clock->enabled ? ktime_add_us(0, clock->now_us) : ktime_get();
}

static void flash_udelay(unsigned long delay)
{
	struct ready_clock_model *clock = &model->ready_clock;

	if (!clock->enabled) {
		udelay(delay);
		return;
	}
	clock->busy_us += delay;
	if (!clock->coarse)
		clock->now_us += delay;
}

static void flash_usleep_range(unsigned long min, unsigned long max)
{
	struct ready_clock_model *clock = &model->ready_clock;

	if (!clock->enabled) {
		usleep_range(min, max);
		return;
	}
	clock->sleeps++;
	clock->now_us += clock->sleep_step_us;
}

#undef readl
#undef writel
#undef writeb
#undef ioread8_rep
#undef iowrite8_rep
#define readl flash_readl
#define writel flash_writel
#define writeb flash_writeb
#define ioread8_rep flash_read_rep
#define iowrite8_rep flash_write_rep
#define devm_platform_get_and_ioremap_resource flash_map_data
#define devm_platform_ioremap_resource flash_map_registers
#define ktime_get flash_ktime_get
#undef udelay
#define udelay flash_udelay
#define usleep_range flash_usleep_range
#include "cnc-nand-body.h"
#undef usleep_range
#undef udelay
#undef ktime_get
#include "cnc-nand-sdk-bbm.h"

static struct mtd_info *flash_mtd(void)
{
	struct cnc_nand *cnc = platform_get_drvdata(model->device);

	return nand_to_mtd(&cnc->chip);
}
static void flash_cleanup(void *unused)
{
	if (model->file) { filp_close(model->file, NULL); flush_delayed_fput(); }
	if (model->mount) kern_unmount(model->mount);
	if (model->registered) cnc_nand_remove(model->device);
	if (model->device) platform_device_unregister(model->device);
	for (unsigned int i = 0; i < FLASH_PAGES; i++) kfree(model->pages[i]);
	kvfree(model->pages);
}
static int flash_case_init(struct kunit *test)
{
	static const struct resource resources[] = {
		DEFINE_RES_MEM(MODEL_DATA, 16), DEFINE_RES_MEM(MODEL_CONTROL, 256),
	};

	model = kunit_kzalloc(test, sizeof(*model), GFP_KERNEL);
	if (!model) return -ENOMEM;
	model->pages = kvcalloc(FLASH_PAGES, sizeof(*model->pages), GFP_KERNEL);
	if (!model->pages) return -ENOMEM;
	model->device = platform_device_register_simple("cnc-nand-kunit", -1, resources, ARRAY_SIZE(resources));
	if (IS_ERR(model->device)) {
		int ret = PTR_ERR(model->device);

		model->device = NULL;
		kvfree(model->pages);
		return ret;
	}
	return kunit_add_action_or_reset(test, flash_cleanup, NULL);
}
static void flash_probe(struct kunit *test)
{
	int ret = cnc_nand_probe(model->device);

	KUNIT_ASSERT_EQ(test, ret, 0);
	model->registered = true;
}
static void probe_discovers_real_core_geometry_and_flash_bbt(struct kunit *test)
{
	unsigned int signatures = 0;
	struct mtd_info *mtd;

	flash_probe(test);
	mtd = flash_mtd();
	KUNIT_EXPECT_EQ(test, mtd->writesize, (u32)FLASH_PAGE);
	KUNIT_EXPECT_EQ(test, mtd->oobsize, (u32)FLASH_OOB);
	KUNIT_EXPECT_EQ(test, mtd->size, (u64)(128 * 1024 * 1024));
	KUNIT_EXPECT_EQ(test, mtd->erasesize, (u32)(FLASH_PAGE * FLASH_BLOCK_PAGES));
	for (unsigned int i = FLASH_PAGES - FLASH_BLOCK_PAGES * 4; i < FLASH_PAGES; i++) {
		u8 *page = flash_page(i, false);

		if (page && (!memcmp(page + FLASH_PAGE + 8, "Bbt0", 4) || !memcmp(page + FLASH_PAGE + 8, "1tbB", 4)))
			signatures++;
	}
	KUNIT_EXPECT_EQ(test, signatures, 2U);
	KUNIT_EXPECT_FALSE(test, model->registers[0] & BIT(9));
	KUNIT_EXPECT_FALSE_MSG(test, model->invalid, "model line %u command %#x addresses %u column %u", model->invalid_line, model->command, model->address_count, model->column);
}
static void page_program_read_and_vendor_oob_use_the_actual_linux_hooks(struct kunit *test)
{
	struct mtd_info *mtd;
	u8 *source = kunit_kmalloc(test, FLASH_PAGE, GFP_KERNEL), *readback = kunit_kmalloc(test, FLASH_PAGE, GFP_KERNEL);
	u8 oob[38], got[38];
	struct mtd_oob_ops ops;
	size_t count;

	KUNIT_ASSERT_NOT_NULL(test, source);
	KUNIT_ASSERT_NOT_NULL(test, readback);
	flash_probe(test);
	mtd = flash_mtd();
	for (unsigned int i = 0; i < FLASH_PAGE; i++) source[i] = i * 29 + 17;
	for (unsigned int i = 0; i < sizeof(oob); i++) oob[i] = i * 7 + 3;
	ops = (struct mtd_oob_ops){ .mode = MTD_OPS_AUTO_OOB, .len = FLASH_PAGE,
		.datbuf = source, .ooblen = sizeof(oob), .oobbuf = oob };
	KUNIT_ASSERT_EQ(test, mtd_write_oob(mtd, 0, &ops), 0);
	KUNIT_EXPECT_EQ(test, ops.retlen, (size_t)FLASH_PAGE);
	KUNIT_EXPECT_EQ(test, ops.oobretlen, sizeof(oob));
	KUNIT_ASSERT_EQ(test, mtd_read(mtd, 0, FLASH_PAGE, &count, readback), 0);
	KUNIT_EXPECT_EQ(test, count, (size_t)FLASH_PAGE);
	KUNIT_EXPECT_MEMEQ(test, source, readback, FLASH_PAGE);
	ops = (struct mtd_oob_ops){ .mode = MTD_OPS_AUTO_OOB, .ooblen = sizeof(got), .oobbuf = got };
	KUNIT_ASSERT_EQ(test, mtd_read_oob(mtd, 0, &ops), 0);
	KUNIT_EXPECT_MEMEQ(test, oob, got, sizeof(oob));
	KUNIT_EXPECT_MEMEQ(test, flash_page(0, false) + FLASH_PAGE + 2, oob, sizeof(oob));
	for (unsigned int i = 52; i < 64; i++)
		KUNIT_EXPECT_EQ(test, flash_page(0, false)[FLASH_PAGE + i], (u8)0xff);
	KUNIT_EXPECT_EQ(test, model->ecc_resets, model->ecc_samples);
	KUNIT_EXPECT_FALSE_MSG(test, model->invalid, "model line %u command %#x addresses %u column %u", model->invalid_line, model->command, model->address_count, model->column);
}
static void ecc_correction_and_uncorrectable_errors_reach_mtd_statistics(struct kunit *test)
{
	struct mtd_info *mtd;
	u8 *source = kunit_kmalloc(test, FLASH_PAGE, GFP_KERNEL), *readback = kunit_kmalloc(test, FLASH_PAGE, GFP_KERNEL);
	size_t count;
	u32 corrected, failed;

	KUNIT_ASSERT_NOT_NULL(test, source);
	KUNIT_ASSERT_NOT_NULL(test, readback);
	flash_probe(test);
	mtd = flash_mtd();
	memset(source, 0xa6, FLASH_PAGE);
	for (unsigned int page = 0; page < 2; page++)
		KUNIT_ASSERT_EQ(test, mtd_write(mtd, page * FLASH_PAGE, FLASH_PAGE, &count, source), 0);
	corrected = mtd->ecc_stats.corrected;
	failed = mtd->ecc_stats.failed;
	flash_page(0, false)[27] ^= BIT(3);
	KUNIT_EXPECT_EQ(test, mtd_read(mtd, 0, FLASH_PAGE, &count, readback), -EUCLEAN);
	KUNIT_EXPECT_MEMEQ(test, source, readback, FLASH_PAGE);
	KUNIT_EXPECT_EQ(test, mtd->ecc_stats.corrected, corrected + 1);
	KUNIT_EXPECT_EQ(test, mtd->ecc_stats.failed, failed);
	flash_page(1, false)[27] ^= BIT(3) | BIT(5);
	KUNIT_EXPECT_EQ(test, mtd_read(mtd, FLASH_PAGE, FLASH_PAGE, &count, readback), -EBADMSG);
	KUNIT_EXPECT_EQ(test, mtd->ecc_stats.failed, failed + 1);
	KUNIT_EXPECT_FALSE_MSG(test, model->invalid, "model line %u command %#x addresses %u column %u", model->invalid_line, model->command, model->address_count, model->column);
}

static void partial_program_and_cached_reads_preserve_other_ecc_steps(struct kunit *test)
{
	u8 *source = kunit_kmalloc(test, FLASH_PAGE, GFP_KERNEL);
	u8 *expected = kunit_kmalloc(test, FLASH_PAGE, GFP_KERNEL);
	u8 *readback = kunit_kmalloc(test, FLASH_PAGE, GFP_KERNEL);
	struct mtd_info *mtd;
	u32 random = 0x1257ac89;
	size_t count;

	KUNIT_ASSERT_NOT_NULL(test, source);
	KUNIT_ASSERT_NOT_NULL(test, expected);
	KUNIT_ASSERT_NOT_NULL(test, readback);
	for (unsigned int i = 0; i < FLASH_PAGE; i++) {
		random ^= random << 13; random ^= random >> 17; random ^= random << 5;
		source[i] = random;
	}
	memset(expected, 0xff, FLASH_PAGE);
	flash_probe(test);
	mtd = flash_mtd();
	KUNIT_ASSERT_EQ(test, mtd->writesize >> mtd->subpage_sft, 512U);
	for (unsigned int step = 0; step < 4; step++) {
		/* A normal partial read may cache this page before another sector
		 * is programmed. The next read must include the newly written data
		 * and all previously programmed sectors, with their original ECC.
		 */
		KUNIT_ASSERT_EQ(test, mtd_read(mtd, 0, FLASH_PAGE - 1, &count, readback), 0);
		KUNIT_ASSERT_EQ(test, count, (size_t)FLASH_PAGE - 1);
		KUNIT_ASSERT_EQ(test, mtd_write(mtd, step * 512, 512, &count, source + step * 512), 0);
		KUNIT_ASSERT_EQ(test, count, (size_t)512);
		memcpy(expected + step * 512, source + step * 512, 512);
		KUNIT_ASSERT_EQ(test, mtd_read(mtd, 0, FLASH_PAGE, &count, readback), 0);
		KUNIT_ASSERT_EQ(test, count, (size_t)FLASH_PAGE);
		KUNIT_EXPECT_MEMEQ_MSG(test, readback, expected, FLASH_PAGE, "after sector %u", step);
	}
	KUNIT_EXPECT_MEMEQ(test, flash_page(0, false), source, FLASH_PAGE);
	for (unsigned int step = 0; step < 4; step++)
		KUNIT_EXPECT_NE(test, memcmp(flash_page(0, false) + FLASH_PAGE + 40 + step * 3,
					   "\xff\xff\xff", 3), 0);
	KUNIT_EXPECT_EQ(test, mtd->ecc_stats.failed, 0U);
	KUNIT_EXPECT_EQ(test, mtd->ecc_stats.corrected, 0U);
	KUNIT_EXPECT_FALSE_MSG(test, model->invalid, "model line %u", model->invalid_line);
}
static void controller_rejects_invalid_operations_and_releases_ce_after_timeout(struct kunit *test)
{
	struct nand_op_instr instructions[] = { NAND_OP_WAIT_RDY(1, 0) };
	struct nand_operation operation = NAND_OPERATION(0, instructions);
	struct cnc_nand *cnc;
	u32 before = 0x40204011;
	unsigned int reads;

	flash_probe(test);
	cnc = platform_get_drvdata(model->device);
	model->registers[0] = before;
	reads = model->reads;
	KUNIT_EXPECT_EQ(test, cnc_exec_op(&cnc->chip, &operation, true), 0);
	KUNIT_EXPECT_EQ(test, model->registers[0], before);
	operation.cs = 1;
	KUNIT_EXPECT_EQ(test, cnc_exec_op(&cnc->chip, &operation, false), -EINVAL);
	operation.cs = 0;
	instructions[0].type = 99;
	KUNIT_EXPECT_EQ(test, cnc_exec_op(&cnc->chip, &operation, false), -EOPNOTSUPP);
	instructions[0] = (struct nand_op_instr)NAND_OP_WAIT_RDY(1, 0);
	model->force_busy = true;
	KUNIT_EXPECT_EQ(test, cnc_exec_op(&cnc->chip, &operation, false), -ETIMEDOUT);
	KUNIT_EXPECT_EQ(test, model->registers[0], before);
	KUNIT_EXPECT_EQ(test, model->reads, reads);
	model->force_busy = false;
	KUNIT_EXPECT_EQ(test, cnc_exec_op(&cnc->chip, &operation, false), 0);
	KUNIT_EXPECT_EQ(test, model->registers[0], before);
	KUNIT_EXPECT_FALSE(test, model->invalid);
}

static int flash_wait_and_reset(unsigned int timeout_ms)
{
	struct nand_op_instr instructions[] = {
		NAND_OP_WAIT_RDY(timeout_ms, 0), NAND_OP_CMD(NAND_CMD_RESET, 0),
	};
	struct nand_operation operation = NAND_OPERATION(0, instructions);
	struct cnc_nand *cnc = platform_get_drvdata(model->device);

	return cnc_exec_op(&cnc->chip, &operation, false);
}

static void ready_poll_completes_immediate_and_short_waits_without_sleep(struct kunit *test)
{
	struct ready_clock_model *clock = &model->ready_clock;
	unsigned int resets;

	flash_probe(test);
	resets = model->resets;
	*clock = (struct ready_clock_model){ .enabled = true, .sleep_step_us = 10 };
	KUNIT_EXPECT_EQ(test, flash_wait_and_reset(0), 0);
	KUNIT_EXPECT_EQ(test, clock->ready_samples, 1U);
	KUNIT_EXPECT_EQ(test, clock->busy_us, 0U);

	*clock = (struct ready_clock_model){
		.enabled = true, .ready_at_us = 20, .sleep_step_us = 10000,
	};
	KUNIT_EXPECT_EQ(test, flash_wait_and_reset(1), 0);
	KUNIT_EXPECT_EQ(test, clock->now_us, 20ULL);
	KUNIT_EXPECT_EQ(test, clock->sleeps, 0U);
	KUNIT_EXPECT_EQ(test, model->resets, resets + 2);
	KUNIT_EXPECT_FALSE(test, model->registers[0] & BIT(9));
}

static void ready_poll_limits_spin_with_a_coarse_clock(struct kunit *test)
{
	struct ready_clock_model *clock = &model->ready_clock;
	unsigned int resets;

	flash_probe(test);
	resets = model->resets;
	*clock = (struct ready_clock_model){
		.enabled = true, .coarse = true, .ready_at_us = 350, .sleep_step_us = 50,
	};
	KUNIT_EXPECT_EQ(test, flash_wait_and_reset(1), 0);
	KUNIT_EXPECT_GT(test, clock->sleeps, 0U);
	KUNIT_EXPECT_GT(test, clock->busy_us, 0U);
	KUNIT_EXPECT_LE(test, clock->busy_us, 200U);
	KUNIT_EXPECT_EQ(test, clock->now_us, 350ULL);
	KUNIT_EXPECT_EQ(test, model->resets, resets + 1);
}

static void ready_poll_shares_one_deadline_and_checks_readiness_at_expiry(struct kunit *test)
{
	struct ready_clock_model *clock = &model->ready_clock;
	unsigned int resets;
	u32 saved_control;

	flash_probe(test);
	resets = model->resets;
	saved_control = model->registers[0];
	*clock = (struct ready_clock_model){
		.enabled = true, .ready_at_us = 20, .sleep_step_us = 50,
	};
	KUNIT_EXPECT_EQ(test, flash_wait_and_reset(0), -ETIMEDOUT);
	KUNIT_EXPECT_EQ(test, clock->ready_samples, 1U);
	KUNIT_EXPECT_EQ(test, clock->now_us, 0ULL);
	KUNIT_EXPECT_EQ(test, model->resets, resets);
	KUNIT_EXPECT_EQ(test, model->registers[0], saved_control);

	*clock = (struct ready_clock_model){
		.enabled = true, .ready_at_us = U64_MAX, .sleep_step_us = 50,
	};
	KUNIT_EXPECT_EQ(test, flash_wait_and_reset(1), -ETIMEDOUT);
	KUNIT_EXPECT_EQ(test, clock->now_us, 1000ULL);
	KUNIT_EXPECT_LE(test, clock->busy_us, 200U);
	KUNIT_EXPECT_EQ(test, model->resets, resets);
	KUNIT_EXPECT_EQ(test, model->registers[0], saved_control);

	/* The first sample at the deadline reports busy; the final read sees ready. */
	*clock = (struct ready_clock_model){
		.enabled = true, .ready_at_us = 1000, .sleep_step_us = 50,
		.late_busy_samples = 1,
	};
	KUNIT_EXPECT_EQ(test, flash_wait_and_reset(1), 0);
	KUNIT_EXPECT_EQ(test, clock->now_us, 1000ULL);
	KUNIT_EXPECT_EQ(test, model->resets, resets + 1);
	KUNIT_EXPECT_EQ(test, model->registers[0], saved_control);
}

static void mapping_errors_leave_no_live_chip_and_allow_a_real_scan_retry(struct kunit *test)
{
	model->mapping_error = 1;
	KUNIT_EXPECT_EQ(test, cnc_nand_probe(model->device), -EBUSY);
	model->mapping_error = 2;
	KUNIT_EXPECT_EQ(test, cnc_nand_probe(model->device), -ENOMEM);
	KUNIT_EXPECT_EQ(test, model->resets, 0U);
	KUNIT_EXPECT_EQ(test, model->programs, 0U);
	model->mapping_error = 0;
	model->invalid_id = true;
	KUNIT_EXPECT_EQ(test, cnc_nand_probe(model->device), -ENODEV);
	KUNIT_EXPECT_FALSE(test, model->registers[0] & BIT(9));
	KUNIT_EXPECT_EQ(test, model->programs, 0U);
	model->invalid_id = false;
	flash_probe(test);
	KUNIT_EXPECT_FALSE(test, model->invalid);
}

static void erase_and_program_failure_are_reported_by_the_real_mtd_core(struct kunit *test)
{
	struct mtd_info *mtd;
	struct erase_info erase = { .addr = 0, .len = FLASH_BLOCK_PAGES * FLASH_PAGE };
	u8 *bytes = kunit_kmalloc(test, FLASH_PAGE, GFP_KERNEL);
	size_t count;

	KUNIT_ASSERT_NOT_NULL(test, bytes);
	memset(bytes, 0x69, FLASH_PAGE);
	flash_probe(test);
	mtd = flash_mtd();
	KUNIT_ASSERT_EQ(test, mtd_write(mtd, 0, FLASH_PAGE, &count, bytes), 0);
	KUNIT_ASSERT_EQ(test, mtd_erase(mtd, &erase), 0);
	KUNIT_EXPECT_NULL(test, flash_page(0, false));
	KUNIT_ASSERT_EQ(test, mtd_read(mtd, 0, FLASH_PAGE, &count, bytes), 0);
	for (unsigned int i = 0; i < FLASH_PAGE; i++) KUNIT_EXPECT_EQ(test, bytes[i], (u8)0xff);
	model->status_fail = true;
	KUNIT_EXPECT_EQ(test, mtd_erase(mtd, &erase), -EIO);
	KUNIT_EXPECT_EQ(test, erase.fail_addr, (u64)0);
	memset(bytes, 0x69, FLASH_PAGE);
	KUNIT_EXPECT_EQ(test, mtd_write(mtd, 0, FLASH_PAGE, &count, bytes), -EIO);
	model->status_fail = false;
	KUNIT_EXPECT_FALSE(test, model->registers[0] & BIT(9));
	KUNIT_EXPECT_FALSE(test, model->invalid);
}

static void bad_block_markers_and_flash_bbt_survive_controller_reprobe(struct kunit *test)
{
	struct mtd_info *mtd;
	unsigned int programs;
	u64 offset = FLASH_PAGE * FLASH_BLOCK_PAGES;

	flash_probe(test);
	mtd = flash_mtd();
	KUNIT_ASSERT_EQ(test, mtd_block_isbad(mtd, offset), 0);
	KUNIT_ASSERT_EQ(test, mtd_block_markbad(mtd, offset), 0);
	KUNIT_EXPECT_EQ(test, mtd_block_isbad(mtd, offset), 1);
	KUNIT_ASSERT_NOT_NULL(test, flash_page(FLASH_BLOCK_PAGES, false));
	KUNIT_EXPECT_EQ(test, flash_page(FLASH_BLOCK_PAGES, false)[FLASH_PAGE], (u8)0);
	programs = model->programs;
	cnc_nand_remove(model->device);
	model->registered = false;
	flash_probe(test);
	KUNIT_EXPECT_EQ(test, mtd_block_isbad(flash_mtd(), offset), 1);
	KUNIT_EXPECT_EQ(test, model->programs, programs); /* Existing tables were read, not recreated. */
	KUNIT_EXPECT_FALSE(test, model->invalid);
}

static void factory_markers_match_sdk_two_bytes_and_two_pages(struct kunit *test)
{
	/* Both bytes on both initial pages are SDK bad-block markers. A marker
	 * on the final page and metadata at byte 2 are deliberately controls.
	 */
	static const struct {
		unsigned int block, page, byte;
		bool bad;
	} cases[] = {
		{1, 0, 0, true}, {2, 1, 0, true},
		{3, 0, 1, true}, {4, 1, 1, true},
		{5, FLASH_BLOCK_PAGES - 1, 0, false}, {6, 0, 2, false},
		{FLASH_PAGES / FLASH_BLOCK_PAGES - 1, 0, 1, true},
	};
	u8 oob[FLASH_OOB];
	unsigned int programs;
	struct mtd_info *mtd;

	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
		u8 *page = flash_page(cases[i].block * FLASH_BLOCK_PAGES + cases[i].page, true);

		KUNIT_ASSERT_NOT_NULL(test, page);
		page[FLASH_PAGE + cases[i].byte] = 0;
	}
	flash_probe(test);
	mtd = flash_mtd();
	KUNIT_ASSERT_EQ(test, cnc_sdk_factory_pattern.offs, 0);
	KUNIT_ASSERT_EQ(test, cnc_sdk_factory_pattern.len, 2);
	KUNIT_ASSERT_TRUE(test, cnc_sdk_factory_pattern.options & CNC_SDK_SCAN2NDPAGE);
	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
		loff_t offset = (loff_t)cases[i].block * FLASH_BLOCK_PAGES * FLASH_PAGE;
		int sdk_bad = cnc_sdk_scan_block_fast(mtd, &cnc_sdk_factory_pattern, offset, oob, 2);

		KUNIT_ASSERT_EQ(test, sdk_bad, (int)cases[i].bad);
		KUNIT_EXPECT_EQ_MSG(test, mtd_block_isbad(mtd, offset), sdk_bad,
			"block %u page %u OOB byte %u", cases[i].block, cases[i].page, cases[i].byte);
	}
	KUNIT_EXPECT_EQ(test, mtd->ecc_stats.badblocks, 5U);
	/* BBT allocation must skip the marked final block and leave its data
	 * untouched, rather than programming a table into a factory-bad block.
	 */
	for (unsigned int byte = 0; byte < FLASH_PAGE; byte++)
		KUNIT_EXPECT_EQ(test, flash_page(FLASH_PAGES - FLASH_BLOCK_PAGES, false)[byte], (u8)0xff);
	programs = model->programs;
	cnc_nand_remove(model->device);
	model->registered = false;
	flash_probe(test);
	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++)
		KUNIT_EXPECT_EQ(test, mtd_block_isbad(flash_mtd(),
			(loff_t)cases[i].block * FLASH_BLOCK_PAGES * FLASH_PAGE), (int)cases[i].bad);
	KUNIT_EXPECT_EQ(test, model->programs, programs);
	KUNIT_EXPECT_FALSE_MSG(test, model->invalid, "model line %u", model->invalid_line);
}

static void unmount_test_jffs2(void)
{
	if (model->file) {
		filp_close(model->file, NULL);
		flush_delayed_fput();
		model->file = NULL;
	}
	if (model->mount) {
		kern_unmount(model->mount);
		model->mount = NULL;
	}
}
static void mount_test_jffs2(struct kunit *test, bool readonly)
{
	struct file_system_type *type = get_fs_type("jffs2");
	struct vfsmount *mount;

	KUNIT_ASSERT_NOT_NULL(test, type);
	mount = vfs_kern_mount(type, SB_KERNMOUNT | (readonly ? SB_RDONLY : 0), "mtd:cnc-nand-kunit-filesystem", NULL);
	put_filesystem(type);
	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR(mount), "JFFS2 mount: %ld", (long)PTR_ERR_OR_ZERO(mount));
	model->mount = mount;
}
static void real_jffs2_file_survives_unmount_and_nand_reprobe_and_readonly_mount(struct kunit *test)
{
	static const char payload[] = "Synthetic NAND test file; not a DSM232 configuration.\n";
	char actual[sizeof(payload)];
	struct path root;
	struct file *denied;
	loff_t position = 0;

	flash_probe(test);
	KUNIT_ASSERT_EQ(test, mtd_add_partition(flash_mtd(), "cnc-nand-kunit-filesystem", TEST_FILESYSTEM_OFFSET, TEST_FILESYSTEM_SIZE), 0);
	mount_test_jffs2(test, false);
	root = (struct path){ .mnt = model->mount, .dentry = model->mount->mnt_root };
	model->file = file_open_root(&root, "configuration-probe.txt", O_CREAT | O_RDWR, 0600);
	if (IS_ERR(model->file)) {
		long error = PTR_ERR(model->file);

		model->file = NULL;
		KUNIT_FAIL(test, "JFFS2 create: %ld", error);
		return;
	}
	KUNIT_ASSERT_EQ(test, kernel_write(model->file, payload, sizeof(payload), &position), (ssize_t)sizeof(payload));
	KUNIT_ASSERT_EQ(test, vfs_fsync(model->file, 0), 0);
	unmount_test_jffs2();
	cnc_nand_remove(model->device);
	model->registered = false;
	flash_probe(test);
	KUNIT_ASSERT_EQ(test, mtd_add_partition(flash_mtd(), "cnc-nand-kunit-filesystem", TEST_FILESYSTEM_OFFSET, TEST_FILESYSTEM_SIZE), 0);
	mount_test_jffs2(test, true);
	root = (struct path){ .mnt = model->mount, .dentry = model->mount->mnt_root };
	model->file = file_open_root(&root, "configuration-probe.txt", O_RDONLY, 0);
	if (IS_ERR(model->file)) {
		long error = PTR_ERR(model->file);

		model->file = NULL;
		KUNIT_FAIL(test, "JFFS2 reopen: %ld", error);
		return;
	}
	position = 0;
	KUNIT_ASSERT_EQ(test, kernel_read(model->file, actual, sizeof(actual), &position), (ssize_t)sizeof(payload));
	KUNIT_EXPECT_MEMEQ(test, actual, payload, sizeof(payload));
	denied = file_open_root(&root, "configuration-probe.txt", O_RDWR, 0);
	if (!IS_ERR(denied)) filp_close(denied, NULL);
	KUNIT_EXPECT_TRUE(test, IS_ERR(denied));
	if (IS_ERR(denied)) KUNIT_EXPECT_EQ(test, PTR_ERR(denied), (long)-EROFS);
	unmount_test_jffs2();
	KUNIT_EXPECT_FALSE_MSG(test, model->invalid, "model line %u command %#x", model->invalid_line, model->command);
}

static struct kunit_case flash_cases[] = {
	KUNIT_CASE(controller_rejects_invalid_operations_and_releases_ce_after_timeout),
	KUNIT_CASE(ready_poll_completes_immediate_and_short_waits_without_sleep),
	KUNIT_CASE(ready_poll_limits_spin_with_a_coarse_clock),
	KUNIT_CASE(ready_poll_shares_one_deadline_and_checks_readiness_at_expiry),
	KUNIT_CASE(mapping_errors_leave_no_live_chip_and_allow_a_real_scan_retry),
	KUNIT_CASE(erase_and_program_failure_are_reported_by_the_real_mtd_core),
	KUNIT_CASE(bad_block_markers_and_flash_bbt_survive_controller_reprobe),
	KUNIT_CASE(factory_markers_match_sdk_two_bytes_and_two_pages),
	KUNIT_CASE(real_jffs2_file_survives_unmount_and_nand_reprobe_and_readonly_mount),

	KUNIT_CASE(probe_discovers_real_core_geometry_and_flash_bbt),
	KUNIT_CASE(page_program_read_and_vendor_oob_use_the_actual_linux_hooks),
	KUNIT_CASE(ecc_correction_and_uncorrectable_errors_reach_mtd_statistics),
	KUNIT_CASE(partial_program_and_cached_reads_preserve_other_ecc_steps),
	{}
};
static struct kunit_suite flash_suite = { .name = "cnc1800l-storage-nand", .init = flash_case_init, .test_cases = flash_cases };
kunit_test_suite(flash_suite);
MODULE_LICENSE("GPL");
