// SPDX-License-Identifier: GPL-2.0-only
/* CNC1800L NAND, ported from the DSM232 Cavium GPL BSP cnc_nand.c.
 * Original copyright: Celestial Semiconductor 2010, Cavium 2011.
 * Original author: Xiaodong Fan <xiaodong.fan@caviumnetworks.com>.
 * The controller still uses the vendor hardware ECC format and flash BBT;
 * operation execution, device lifetime and OOB layout use current MTD APIs.
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mtd/bbm.h>
#include <linux/mtd/rawnand.h>
#include <linux/mtd/partitions.h>
#include <linux/platform_device.h>
#include "cnc1800l-ecc.h"

#define CNC_CE_FORCE_LOW BIT(9)
#define CNC_STATUS 0x30
#define CNC_NAND_READY BIT(0)
#define CNC_READY_SPIN_US 200
#define CNC_ECC_CODE 0x40
#define CNC_ECC_ADDRESS 0x48
#define CNC_CLE 4
#define CNC_ALE 8

struct cnc_nand {
	struct nand_controller controller;
	struct nand_chip chip;
	void __iomem *registers;
	void __iomem *data;
	resource_size_t physical_data;
	struct nand_bbt_descr badblock_pattern;
};

static u8 cnc_good_block_marker[] = { 0xff, 0xff };

static void cnc_ce(struct cnc_nand *cnc, bool active)
{
	u32 value = readl(cnc->registers);

	if (active)
		value |= CNC_CE_FORCE_LOW;
	else
		value &= ~CNC_CE_FORCE_LOW;
	writel(value, cnc->registers);
}

static int cnc_wait_ready(struct cnc_nand *cnc, unsigned int timeout_ms)
{
	void __iomem *status = cnc->registers + CNC_STATUS;
	ktime_t start, deadline, spin_deadline;
	unsigned int spin_left = CNC_READY_SPIN_US;

	if (!timeout_ms)
		return readl(status) & CNC_NAND_READY ? 0 : -ETIMEDOUT;

	start = ktime_get();
	deadline = ktime_add_ms(start, timeout_ms);
	spin_deadline = min(deadline, ktime_add_us(start, CNC_READY_SPIN_US));

	/* Poll through the short SDR page-read busy interval. Sleeping here
	 * can cost a scheduler tick per page on a low-resolution kernel.
	 * Longer operations keep sleeping against the same absolute deadline.
	 */
	for (;;) {
		ktime_t now;

		if (readl(status) & CNC_NAND_READY)
			return 0;
		now = ktime_get();
		if (!ktime_before(now, deadline))
			return readl(status) & CNC_NAND_READY ? 0 : -ETIMEDOUT;

		/* The count also bounds busy polling with a coarse clocksource. */
		if (spin_left && !ktime_after(ktime_add_us(now, 1), spin_deadline)) {
			spin_left--;
			udelay(1);
		} else {
			usleep_range(1, 2);
		}
	}
}

static int cnc_exec_op(struct nand_chip *chip, const struct nand_operation *op,
		       bool check_only)
{
	struct cnc_nand *cnc = nand_get_controller_data(chip);
	const struct nand_op_instr *instr;
	unsigned int n, i;
	int ret = 0;

	if (op->cs != 0)
		return -EINVAL;
	for (n = 0; n < op->ninstrs; n++) {
		switch (op->instrs[n].type) {
		case NAND_OP_CMD_INSTR:
		case NAND_OP_ADDR_INSTR:
		case NAND_OP_DATA_IN_INSTR:
		case NAND_OP_DATA_OUT_INSTR:
		case NAND_OP_WAITRDY_INSTR:
			break;
		default:
			return -EOPNOTSUPP;
		}
	}
	if (check_only)
		return 0;
	cnc_ce(cnc, true);
	for (n = 0; n < op->ninstrs && !ret; n++) {
		instr = &op->instrs[n];
		switch (instr->type) {
		case NAND_OP_CMD_INSTR:
			writeb(instr->ctx.cmd.opcode, cnc->data + CNC_CLE);
			break;
		case NAND_OP_ADDR_INSTR:
			for (i = 0; i < instr->ctx.addr.naddrs; i++)
				writeb(instr->ctx.addr.addrs[i], cnc->data + CNC_ALE);
			break;
		case NAND_OP_DATA_IN_INSTR:
			ioread8_rep(cnc->data, instr->ctx.data.buf.in,
				     instr->ctx.data.len);
			break;
		case NAND_OP_DATA_OUT_INSTR:
			iowrite8_rep(cnc->data, instr->ctx.data.buf.out,
				      instr->ctx.data.len);
			break;
		case NAND_OP_WAITRDY_INSTR:
			ret = cnc_wait_ready(cnc, instr->ctx.waitrdy.timeout_ms);
			break;
		}
		if (instr->delay_ns)
			ndelay(instr->delay_ns);
	}
	cnc_ce(cnc, false);
	return ret;
}

static void cnc_ecc_hwctl(struct nand_chip *chip, int mode)
{
	struct cnc_nand *cnc = nand_get_controller_data(chip);

	/* Vendor hardware starts/resets ECC accumulation on this aperture. */
	writel(cnc->physical_data, cnc->registers + CNC_ECC_ADDRESS);
}

static int cnc_ecc_calculate(struct nand_chip *chip, const u8 *data, u8 *ecc)
{
	struct cnc_nand *cnc = nand_get_controller_data(chip);
	u32 code = readl(cnc->registers + CNC_ECC_CODE);

	ecc[0] = code;
	ecc[1] = code >> 8;
	ecc[2] = code >> 16;
	return 0;
}

static int cnc_ecc_correct(struct nand_chip *chip, u8 *data, u8 *stored, u8 *calc)
{
	u32 difference = (stored[0] ^ calc[0]) |
			 ((stored[1] ^ calc[1]) << 8) |
			 ((stored[2] ^ calc[2]) << 16);

	return cnc1800l_correct_syndrome(data, difference);
}

/* Preserve *all* vendor ECC-reserved bytes, not just chip->ecc.total:
 * 2KiB/64B flash uses bytes 40..63 (first 12 actually used), not 52..63.
 * Moving these bytes would make the existing filesystem/BBT unreadable.
 */
static int cnc_oob_ecc(struct mtd_info *mtd, int section,
		       struct mtd_oob_region *region)
{
	if (mtd->oobsize == 16) {
		if (section > 1)
			return -ERANGE;
		region->offset = section ? 6 : 0;
		region->length = section ? 2 : 4;
		return 0;
	}
	if (section)
		return -ERANGE;
	region->offset = mtd->oobsize == 64 ? 40 : 80;
	region->length = mtd->oobsize - region->offset;
	return 0;
}

static int cnc_oob_free(struct mtd_info *mtd, int section,
			struct mtd_oob_region *region)
{
	if (section)
		return -ERANGE;
	region->offset = mtd->oobsize == 16 ? 8 : 2;
	region->length = mtd->oobsize == 16 ? 8 :
			 mtd->oobsize == 64 ? 38 : 78;
	return 0;
}

static const struct mtd_ooblayout_ops cnc_ooblayout = {
	.ecc = cnc_oob_ecc,
	.free = cnc_oob_free,
};

static int cnc_attach_chip(struct nand_chip *chip)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct cnc_nand *cnc = nand_get_controller_data(chip);

	if (chip->options & NAND_BUSWIDTH_16)
		return -EOPNOTSUPP;
	if (mtd->writesize < 512 ||
	    (mtd->oobsize != 16 && mtd->oobsize != 64 && mtd->oobsize != 128))
		return -EOPNOTSUPP;
	chip->ecc.engine_type = NAND_ECC_ENGINE_TYPE_ON_HOST;
	chip->ecc.placement = NAND_ECC_PLACEMENT_OOB;
	chip->ecc.algo = NAND_ECC_ALGO_HAMMING;
	chip->ecc.size = 512;
	chip->ecc.bytes = 3;
	chip->ecc.strength = 1;
	chip->ecc.options = NAND_ECC_GENERIC_ERASED_CHECK;
	chip->ecc.hwctl = cnc_ecc_hwctl;
	chip->ecc.calculate = cnc_ecc_calculate;
	chip->ecc.correct = cnc_ecc_correct;
	mtd_set_ooblayout(mtd, &cnc_ooblayout);
	/* The SDK flash-BBT scanner checks BOTH initial OOB bytes on large
	 * pages, even on an 8-bit bus. The current default checks just byte 0
	 * and would miss an existing byte-1 marker when rebuilding the BBT.
	 * Embedded storage belongs to this controller, not the core allocator.
	 */
	cnc->badblock_pattern = (struct nand_bbt_descr) {
		.offs = mtd->writesize > 512 ? 0 : 5,
		.len = mtd->writesize > 512 ? 2 : 1,
		.pattern = cnc_good_block_marker,
	};
	chip->badblock_pattern = &cnc->badblock_pattern;
	chip->options |= NAND_BBM_FIRSTPAGE | NAND_BBM_SECONDPAGE;
	return 0;
}

static const struct nand_controller_ops cnc_controller_ops = {
	.attach_chip = cnc_attach_chip,
	.exec_op = cnc_exec_op,
};

static int cnc_nand_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct cnc_nand *cnc;
	struct resource *res;
	struct mtd_info *mtd;
	int ret;

	cnc = devm_kzalloc(dev, sizeof(*cnc), GFP_KERNEL);
	if (!cnc)
		return -ENOMEM;
	cnc->data = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(cnc->data))
		return PTR_ERR(cnc->data);
	cnc->physical_data = res->start;
	cnc->registers = devm_platform_ioremap_resource(pdev, 1);
	if (IS_ERR(cnc->registers))
		return PTR_ERR(cnc->registers);
	platform_set_drvdata(pdev, cnc);
	nand_controller_init(&cnc->controller);
	cnc->controller.ops = &cnc_controller_ops;
	cnc->chip.controller = &cnc->controller;
	nand_set_controller_data(&cnc->chip, cnc);
	nand_set_flash_node(&cnc->chip, dev->of_node);
	cnc->chip.bbt_options = NAND_BBT_USE_FLASH;
	mtd = nand_to_mtd(&cnc->chip);
	mtd->dev.parent = dev;
	mtd->owner = THIS_MODULE;
	mtd->name = "cnc-nand";
	ret = nand_scan(&cnc->chip, 1);
	if (ret)
		return ret;
	ret = mtd_device_register(mtd, NULL, 0);
	if (ret)
		nand_cleanup(&cnc->chip);
	return ret;
}

static void cnc_nand_remove(struct platform_device *pdev)
{
	struct cnc_nand *cnc = platform_get_drvdata(pdev);

	mtd_device_unregister(nand_to_mtd(&cnc->chip));
	nand_cleanup(&cnc->chip);
	cnc_ce(cnc, false);
}

static const struct of_device_id cnc_nand_of_match[] = {
	{ .compatible = "celestial,cnc1800l-nand" },
	{ }
};
MODULE_DEVICE_TABLE(of, cnc_nand_of_match);

static struct platform_driver cnc_nand_driver = {
	.probe = cnc_nand_probe,
	.remove = cnc_nand_remove,
	.driver = {
		.name = "cnc1800l-nand",
		.of_match_table = cnc_nand_of_match,
	},
};
module_platform_driver(cnc_nand_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("CNC1800L NAND with vendor-compatible hardware ECC/OOB");
