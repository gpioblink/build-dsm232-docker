// SPDX-License-Identifier: GPL-2.0-only
/* Full upstream DW host and real MMC/DMA/IRQ APIs. The controller register,
 * FIFO and card memory below are a synthetic CNC1800L-shaped device. */
#include <kunit/test.h>
#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/dma-direct.h>
#include <linux/hardirq.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/irqdomain.h>
#include <linux/kthread.h>
#include <linux/mfd/syscon.h>
#include <linux/mmc/card.h>
#include <linux/mmc/host.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/sd.h>
#include <linux/mmc/sdio.h>
#include <linux/mmc/sdio_func.h>
#include <linux/mmc/slot-gpio.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/reset.h>
#include <linux/scatterlist.h>
#include <linux/vmalloc.h>
#include "../../drivers/mmc/host/dw_mmc.h"
#include "../../drivers/mmc/core/core.h"
#include "cnc-sdio-host-compat.h"

struct host_model {
	struct dw_mci *host;
	struct platform_device *pdev;
	struct fwnode_handle *node;
	struct irq_domain *domain;
	struct workqueue_struct *queue;
	struct work_struct command;
	struct mmc_card card;
	struct sdio_func function;
	struct regmap *maps[2];
	u32 regs[0x1000 / 4], banks[2][256];
	u8 card_memory[0x20000];
	unsigned int irq, commands, discovery_commands, dma_commands, pio_commands, descriptors, delays, function_irqs;
	unsigned int fifo_bytes, bytes, address;
	u32 command_word, argument;
	bool write, increment, registered, invalid, driver_added, device_added, attached;
	u32 error, command_error;
};
static struct host_model *m;
static bool dma_mode = true;
static unsigned int fifo_depth = 32;
static void command_work(struct work_struct *work);
static struct mmc_host *controller_mmc(void)
{
#ifdef CNC_HOST_HAS_SLOT
	return m->host->slot ? m->host->slot->mmc : NULL;
#else
	return m->host->mmc;
#endif
}
static u32 register_read(const volatile void __iomem *p)
{
	unsigned long offset = (unsigned long)p - (unsigned long)m->regs;
	if (offset >= sizeof(m->regs)) return readl(p); /* coherent descriptor polling */
	if (offset & 3) { m->invalid = true; return 0; }
	if (offset == SDMMC_MINTSTS) return m->regs[SDMMC_RINTSTS / 4] & m->regs[SDMMC_INTMASK / 4];
	if (offset == SDMMC_STATUS) {
		unsigned int words = m->bytes > m->fifo_bytes ? DIV_ROUND_UP(m->bytes - m->fifo_bytes, 4) : 0;
		return (m->write ? 0 : min(words, fifo_depth)) << 17;
	}
	return m->regs[offset / 4];
}
static void register_write(u32 value, volatile void __iomem *p)
{
	unsigned long offset = (unsigned long)p - (unsigned long)m->regs;
	if (offset >= sizeof(m->regs) || offset & 3) { m->invalid = true; return; }
	if (offset == SDMMC_RINTSTS || offset == SDMMC_IDSTS) { m->regs[offset / 4] &= ~value; return; }
	m->regs[offset / 4] = value;
	if (offset == SDMMC_CTRL) m->regs[offset / 4] &= ~SDMMC_CTRL_ALL_RESET_FLAGS;
	if (offset == SDMMC_BMOD) m->regs[offset / 4] &= ~SDMMC_IDMAC_SWRESET;
	if (offset == SDMMC_CMD && (value & SDMMC_CMD_START)) {
		m->regs[offset / 4] &= ~SDMMC_CMD_START;
		if (!(value & SDMMC_CMD_UPD_CLK)) {
			m->command_word = value; m->argument = m->regs[SDMMC_CMDARG / 4];
			queue_work(m->queue, &m->command);
		}
	}
}
static void fifo_read(const void __iomem *p, void *dst, unsigned long words)
{
	if (p != (void *)m->regs + 0x100) m->invalid = true;
	for (unsigned long i = 0; i < words * 4; i++) {
		((u8 *)dst)[i] = m->fifo_bytes < m->bytes ? m->card_memory[(m->address + (m->increment ? m->fifo_bytes : 0)) & 0x1ffff] : 0;
		m->fifo_bytes++;
	}
}
static void fifo_write(void __iomem *p, const void *src, unsigned long words)
{
	if (p != (void *)m->regs + 0x100) m->invalid = true;
	for (unsigned long i = 0; i < words * 4; i++) {
		if (m->fifo_bytes < m->bytes) m->card_memory[(m->address + (m->increment ? m->fifo_bytes : 0)) & 0x1ffff] = ((const u8 *)src)[i];
		m->fifo_bytes++;
	}
}
static u32 fifo_word_read(void __iomem *p)
{
	u32 value;
	fifo_read(p, &value, 1);
	return value;
}
static void fifo_word_write(void __iomem *p, u32 value)
{
	fifo_write(p, &value, 1);
}
#undef readl
#undef writel
#undef readl_relaxed
#undef writel_relaxed
#undef mci_fifo_readl
#undef mci_fifo_writel
#undef ioread32_rep
#undef iowrite32_rep
#define readl register_read
#define writel register_write
#define readl_relaxed register_read
#define writel_relaxed register_write
#define mci_fifo_readl fifo_word_read
#define mci_fifo_writel fifo_word_write
#define ioread32_rep fifo_read
#define iowrite32_rep fifo_write
#include "cnc-sdio-host-body.h"
#undef readl
#undef writel
#undef readl_relaxed
#undef writel_relaxed
#undef ioread32_rep
#undef iowrite32_rep

static int bank_read(void *context, unsigned int reg, unsigned int *value) { *value = ((u32 *)context)[reg / 2]; return 0; }
static int bank_write(void *context, unsigned int reg, unsigned int value) { ((u32 *)context)[reg / 2] = value; return 0; }
static const struct regmap_bus bank_bus = {.reg_read = bank_read, .reg_write = bank_write};
static struct regmap *lookup(struct device_node *node, const char *name) { return m->maps[strstr(name, "pinmux") ? 1 : 0]; }
static void init_delay(unsigned int milliseconds) { m->delays += milliseconds; }
#define syscon_regmap_lookup_by_phandle lookup
#define msleep init_delay
#define writel register_write
#include "cnc-sdio-init.h"
#include "cnc-sdio-ios.h"
#undef writel
#undef msleep
#undef syscon_regmap_lookup_by_phandle
static const struct dw_mci_drv_data cnc_data = {.init = cnc_dw_init, .set_ios = cnc_dw_set_ios};

static void raise_irq(u32 status, u32 dma_status)
{
	unsigned long flags;
	if (!(m->regs[SDMMC_CTRL / 4] & SDMMC_CTRL_INT_ENABLE)) m->invalid = true;
	m->regs[SDMMC_RINTSTS / 4] |= status; m->regs[SDMMC_IDSTS / 4] |= dma_status;
	local_irq_save(flags); irq_enter_rcu(); generic_handle_irq(m->irq); irq_exit_rcu(); local_irq_restore(flags);
}
static void command_work(struct work_struct *work)
{
	struct dw_mci *host = m->host;
	u32 cmd = m->command_word & 63, arg = m->argument;
	/* Real mmc_add_host/rescan sends GO_IDLE even with all three scan
	 * protocols disabled. This deliberately does not emulate enumeration. */
	if (cmd == MMC_GO_IDLE_STATE && !m->attached) {
		m->discovery_commands++;
		raise_irq(SDMMC_INT_CMD_DONE, 0);
		return;
	}
	m->commands++;
	if (m->command_word & SDMMC_CMD_USE_HOLD_REG) m->invalid = true;
	if (cmd == SD_IO_RW_DIRECT) {
		unsigned int addr = (arg >> 9) & 0x1ffff;
		if (m->command_error) {
			u32 error = m->command_error;
			m->command_error = 0;
			raise_irq(error | SDMMC_INT_CMD_DONE, 0);
			return;
		}
		if (arg & BIT(31)) m->card_memory[addr] = arg & 255;
		m->regs[SDMMC_RESP0 / 4] = m->card_memory[addr];
		raise_irq(SDMMC_INT_CMD_DONE, 0); return;
	}
	if (cmd != SD_IO_RW_EXTENDED) { m->invalid = true; raise_irq(SDMMC_INT_CMD_DONE, 0); return; }
	m->write = !!(arg & BIT(31)); m->increment = !!(arg & BIT(26));
	m->address = (arg >> 9) & 0x1ffff; m->bytes = m->regs[SDMMC_BYTCNT / 4]; m->fifo_bytes = 0;
	unsigned int count = arg & 0x1ff;
	unsigned int expected = (arg & BIT(27)) ? count * m->regs[SDMMC_BLKSIZ / 4] : (count ?: 512);
	if (!(m->command_word & SDMMC_CMD_DAT_EXP) ||
	    !!(m->command_word & SDMMC_CMD_DAT_WR) != m->write || expected != m->bytes)
		m->invalid = true;
	m->regs[SDMMC_RESP0 / 4] = 0;
	if (host->using_dma) {
		struct idmac_desc *desc = host->sg_cpu;
		unsigned int transferred = 0;
		u32 enabled = SDMMC_CTRL_USE_IDMAC | SDMMC_CTRL_DMA_ENABLE;
		if ((m->regs[SDMMC_CTRL / 4] & enabled) != enabled ||
		    !(m->regs[SDMMC_BMOD / 4] & SDMMC_IDMAC_ENABLE) ||
		    !(m->regs[SDMMC_IDINTEN / 4] & (m->write ? SDMMC_IDMAC_INT_TI : SDMMC_IDMAC_INT_RI)))
			m->invalid = true;
		m->dma_commands++;
#ifdef CNC_HOST_HAS_SLOT
		unsigned int count = host->ring_size;
#else
		unsigned int count = host->desc_num;
#endif
		for (unsigned int i = 0; i < count; i++, desc++) {
			u32 flags = le32_to_cpu(desc->des0), bytes = le32_to_cpu(desc->des1) & 0x1fff;
			if (!(flags & IDMAC_DES0_OWN) || !bytes || bytes > m->bytes - transferred) { m->invalid = true; break; }
			if (!!(flags & IDMAC_DES0_FD) != !i || bytes > 4096 ||
			    m->regs[SDMMC_DBADDR / 4] != host->sg_dma ||
			    (!(flags & IDMAC_DES0_LD) &&
			     (!(flags & IDMAC_DES0_CH) || le32_to_cpu(desc->des3) != host->sg_dma + (i + 1) * sizeof(*desc))) ||
			    ((flags & IDMAC_DES0_LD) && (flags & (IDMAC_DES0_CH | IDMAC_DES0_DIC)))) m->invalid = true;
			u8 *data = phys_to_virt(dma_to_phys(&m->pdev->dev, le32_to_cpu(desc->des2)));
			for (unsigned int j = 0; j < bytes; j++) {
				u8 *card = &m->card_memory[(m->address + (m->increment ? transferred + j : 0)) & 0x1ffff];
				if (m->write) *card = data[j]; else data[j] = *card;
			}
			transferred += bytes; m->descriptors++; desc->des0 &= cpu_to_le32(~IDMAC_DES0_OWN);
			if (flags & IDMAC_DES0_LD) break;
		}
		if (transferred != m->bytes) m->invalid = true;
		raise_irq(SDMMC_INT_CMD_DONE | SDMMC_INT_DATA_OVER | m->error,
			SDMMC_IDMAC_INT_NI | (m->write ? SDMMC_IDMAC_INT_TI : SDMMC_IDMAC_INT_RI));
	} else {
		m->pio_commands++;
		raise_irq(SDMMC_INT_CMD_DONE, 0);
		while (m->fifo_bytes < m->bytes) {
			unsigned int before = m->fifo_bytes;
			raise_irq(m->write ? SDMMC_INT_TXDR : SDMMC_INT_RXDR, 0);
			if (m->fifo_bytes == before) { m->invalid = true; break; }
		}
		raise_irq(SDMMC_INT_DATA_OVER | m->error, 0);
	}
	m->error = 0;
}
static void chip_nop(struct irq_data *d) {}
static struct irq_chip chip = {.name = "cnc-dw-fixture", .irq_ack = chip_nop, .irq_mask = chip_nop, .irq_unmask = chip_nop};
static int irq_map(struct irq_domain *d, unsigned int irq, irq_hw_number_t n) { irq_set_chip_and_handler(irq, &chip, handle_level_irq); return 0; }
static const struct irq_domain_ops irq_ops = {.map = irq_map, .xlate = irq_domain_xlate_onecell};
static const struct property_entry props[] = {
	PROPERTY_ENTRY_U32("clock-frequency", 47250000), PROPERTY_ENTRY_U32("max-frequency", 47250000),
	PROPERTY_ENTRY_U32("bus-width", 4), PROPERTY_ENTRY_U32("data-addr", 0x100),
	PROPERTY_ENTRY_BOOL("non-removable"), PROPERTY_ENTRY_BOOL("disable-wp"), PROPERTY_ENTRY_BOOL("cap-sdio-irq"),
	/* Suppress autonomous discovery; card/function attachment is a fixture. */
	PROPERTY_ENTRY_BOOL("no-sdio"), PROPERTY_ENTRY_BOOL("no-sd"), PROPERTY_ENTRY_BOOL("no-mmc"), {}
};
static int fixture_probe(struct platform_device *pdev)
{
#ifdef CNC_HOST_HAS_SLOT
	m->host = devm_kzalloc(&pdev->dev, sizeof(*m->host), GFP_KERNEL); if (!m->host) return -ENOMEM;
	m->host->dev = &pdev->dev;
#else
	m->host = dw_mci_alloc_host(&pdev->dev); if (IS_ERR(m->host)) return PTR_ERR(m->host);
#endif
	m->host->regs = (void __iomem *)m->regs; m->host->phy_regs = 0x80290000;
	m->host->irq = m->irq; m->host->drv_data = &cnc_data;
	int ret = dw_mci_probe(m->host); if (!ret) m->registered = true; return ret;
}
static void fixture_remove(struct platform_device *pdev) { if (m->registered) { dw_mci_remove(m->host); m->registered = false; } }
static struct platform_driver fixture_driver = {.probe = fixture_probe, .remove = fixture_remove, .driver = {.name = "cnc-sdio-host-fixture"}};
static void cleanup(void *unused)
{
	if (!IS_ERR_OR_NULL(m->pdev)) {
		if (m->registered) {
			struct mmc_host *mmc = controller_mmc();
			if (m->function.irq_handler) {
				sdio_claim_host(&m->function);
				sdio_release_irq(&m->function);
				sdio_release_host(&m->function);
			}
			flush_work(&mmc->sdio_irq_work);
			mmc->card = NULL;
		}
		if (m->device_added) platform_device_unregister(m->pdev);
		else platform_device_put(m->pdev);
	}
	if (m->driver_added) platform_driver_unregister(&fixture_driver);
	if (m->queue) { flush_workqueue(m->queue); destroy_workqueue(m->queue); }
	if (m->irq) irq_dispose_mapping(m->irq);
	if (m->domain) irq_domain_remove(m->domain);
	if (m->node) irq_domain_free_fwnode(m->node);
	for (unsigned int i = 0; i < 2; i++) if (!IS_ERR_OR_NULL(m->maps[i])) regmap_exit(m->maps[i]);
}
static int setup_host(struct kunit *test)
{
	struct regmap_config config = {.reg_bits = 32, .val_bits = 32, .reg_stride = 4, .max_register = 0x1fc};
	int ret;
	m = kunit_kzalloc(test, sizeof(*m), GFP_KERNEL); if (!m) return -ENOMEM;
	ret = kunit_add_action_or_reset(test, cleanup, NULL); if (ret) return ret;
	m->queue = alloc_ordered_workqueue("cnc-card-fixture", 0); if (!m->queue) return -ENOMEM;
	INIT_WORK(&m->command, command_work);
	m->node = irq_domain_alloc_named_fwnode("cnc-dw-irq"); if (!m->node) return -ENOMEM;
	m->domain = irq_domain_create_linear(m->node, 32, &irq_ops, m); if (!m->domain) return -ENOMEM;
	m->irq = irq_create_mapping(m->domain, 18); if (!m->irq) return -ENOMEM;
	for (unsigned int i = 0; i < 2; i++) { config.val_bits = i ? 16 : 32; config.reg_stride = i ? 2 : 4; config.max_register = i ? 0xfe : 0x1fc;
		m->maps[i] = regmap_init(NULL, &bank_bus, m->banks[i], &config); if (IS_ERR(m->maps[i])) return PTR_ERR(m->maps[i]); }
	m->regs[SDMMC_VERID / 4] = 0x5342230a;
	m->regs[SDMMC_HCON / 4] = BIT(7) | (dma_mode ? 0 : 3 << 16);
	m->regs[SDMMC_FIFOTH / 4] = (fifo_depth - 1) << 16;
	ret = platform_driver_register(&fixture_driver); if (ret) return ret;
	m->driver_added = true;
	m->pdev = platform_device_alloc("cnc-sdio-host-fixture", PLATFORM_DEVID_NONE); if (!m->pdev) return -ENOMEM;
	ret = device_create_managed_software_node(&m->pdev->dev, props, NULL); if (ret) return ret;
	{ u32 hz; ret = device_property_read_u32(&m->pdev->dev, "clock-frequency", &hz); if (ret) return ret; }
	m->pdev->dev.coherent_dma_mask = DMA_BIT_MASK(32); m->pdev->dev.dma_mask = &m->pdev->dev.coherent_dma_mask;
	ret = platform_device_add(m->pdev); if (ret) return ret;
	m->device_added = true;
	if (!m->registered) return -ENODEV;
	struct mmc_host *mmc = controller_mmc();
	flush_delayed_work(&mmc->detect); mmc->rescan_disable = 1;
	m->card.host = mmc; m->card.type = MMC_TYPE_SDIO; m->card.cccr.multi_block = 1;
	m->card.cccr.sdio_vsn = SDIO_SDIO_REV_3_00; mmc->card = &m->card;
	m->function.card = &m->card; m->function.num = 1; m->function.cur_blksize = 512; m->function.max_blksize = 512;
	m->card.sdio_funcs = 1; m->card.sdio_func[0] = &m->function;
	m->attached = true;
	mmc->ios.clock = 47250000; mmc->ios.power_mode = MMC_POWER_ON; mmc->ios.bus_width = MMC_BUS_WIDTH_4;
	mmc->ops->set_ios(mmc, &mmc->ios);
	return 0;
}
static void real_probe_and_cmd52(struct kunit *test)
{
	KUNIT_ASSERT_EQ(test, setup_host(test), 0); struct mmc_host *mmc = controller_mmc(); int error;
	sdio_claim_host(&m->function); sdio_writeb(&m->function, 0x5a, 0x100, &error);
	KUNIT_EXPECT_EQ(test, error, 0); KUNIT_EXPECT_EQ(test, sdio_readb(&m->function, 0x100, &error), (u8)0x5a);
	KUNIT_EXPECT_EQ(test, error, 0); sdio_release_host(&m->function);
	KUNIT_EXPECT_EQ(test, mmc->actual_clock, 47250000U);
	KUNIT_EXPECT_EQ(test, m->regs[0x9c / 4], 0x00010001U);
	KUNIT_EXPECT_EQ(test, m->commands, 2U); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void pio_short_and_odd_cmd53_roundtrips(struct kunit *test)
{
	const unsigned int sizes[] = {1, 2, 3, 4, 7, 31, 63, 127, 129, 511, 512, 513, 1023};
	dma_mode = false;
	KUNIT_ASSERT_EQ(test, setup_host(test), 0);
	u8 *src = kunit_kmalloc(test, 1032, GFP_KERNEL), *dst = kunit_kmalloc(test, 1032, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, src); KUNIT_ASSERT_NOT_NULL(test, dst);
	for (unsigned int n = 0; n < ARRAY_SIZE(sizes); n++) {
		unsigned int size = sizes[n];
		memset(src, 0xa5, 1032); memset(dst, 0x5a, 1032);
		for (unsigned int i = 0; i < size; i++) src[i + 1] = (i * 37 + size) & 255;
		sdio_claim_host(&m->function);
		int tx = sdio_memcpy_toio(&m->function, 0x1000, src + 1, size);
		int rx = sdio_memcpy_fromio(&m->function, dst + 1, 0x1000, size);
		sdio_release_host(&m->function);
		KUNIT_ASSERT_EQ(test, tx, 0); KUNIT_ASSERT_EQ(test, rx, 0);
		KUNIT_EXPECT_MEMEQ(test, src + 1, dst + 1, size);
		KUNIT_EXPECT_MEMEQ(test, src + 1, m->card_memory + 0x1000, size);
		KUNIT_EXPECT_EQ(test, dst[0], (u8)0x5a); KUNIT_EXPECT_EQ(test, dst[size + 1], (u8)0x5a);
	}
	KUNIT_EXPECT_EQ(test, m->dma_commands, 0U); KUNIT_EXPECT_GT(test, m->pio_commands, 26U);
	KUNIT_EXPECT_FALSE(test, m->invalid);
	kunit_info(test, "Host PIO roundtrips: %zu\n", ARRAY_SIZE(sizes));
}
static void idmac_multiblock_scatter_roundtrip(struct kunit *test)
{
	dma_mode = true;
	KUNIT_ASSERT_EQ(test, setup_host(test), 0);
	const unsigned int bytes = 32768;
	u8 *src = kunit_kmalloc(test, bytes, GFP_KERNEL), *dst = kunit_kmalloc(test, bytes, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, src); KUNIT_ASSERT_NOT_NULL(test, dst);
	for (unsigned int i = 0; i < bytes; i++) src[i] = (i * 17 + (i >> 8)) & 255;
	memset(dst, 0, bytes);
	sdio_claim_host(&m->function);
	int tx = sdio_memcpy_toio(&m->function, 0x4000, src, bytes);
	int rx = sdio_memcpy_fromio(&m->function, dst, 0x4000, bytes);
	sdio_release_host(&m->function);
	KUNIT_ASSERT_EQ(test, tx, 0); KUNIT_ASSERT_EQ(test, rx, 0);
	KUNIT_EXPECT_MEMEQ(test, src, dst, bytes);
	KUNIT_EXPECT_MEMEQ(test, src, m->card_memory + 0x4000, bytes);
	KUNIT_EXPECT_EQ(test, m->dma_commands, 2U); KUNIT_EXPECT_EQ(test, m->pio_commands, 0U);
	KUNIT_EXPECT_EQ(test, m->descriptors, 16U); KUNIT_EXPECT_FALSE(test, m->invalid);
	kunit_info(test, "Host DMA payload bytes: %u; descriptors: %u\n", bytes * 2, m->descriptors);
}
static void dma_alignment_fallback_and_crc_recovery(struct kunit *test)
{
	dma_mode = true;
	KUNIT_ASSERT_EQ(test, setup_host(test), 0);
	u8 *buf = kunit_kmalloc(test, 1024, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, buf); memset(buf, 0x96, 1024);
	sdio_claim_host(&m->function);
	int odd = sdio_memcpy_toio(&m->function, 0x1000, buf + 1, 513);
	m->error = SDMMC_INT_DCRC;
	int crc = sdio_memcpy_fromio(&m->function, buf, 0x1000, 512);
	int retry = sdio_memcpy_fromio(&m->function, buf, 0x1000, 512);
	sdio_release_host(&m->function);
	KUNIT_EXPECT_EQ(test, odd, 0); KUNIT_EXPECT_EQ(test, crc, -EILSEQ); KUNIT_EXPECT_EQ(test, retry, 0);
	KUNIT_EXPECT_MEMEQ(test, buf, m->card_memory + 0x1000, 512);
	KUNIT_EXPECT_EQ(test, m->pio_commands, 2U); KUNIT_EXPECT_EQ(test, m->dma_commands, 2U);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void command_timeout_returns_error_and_next_cmd52_works(struct kunit *test)
{
	dma_mode = true;
	KUNIT_ASSERT_EQ(test, setup_host(test), 0);
	int timeout, retry;
	sdio_claim_host(&m->function);
	m->command_error = SDMMC_INT_RTO;
	sdio_readb(&m->function, 0x100, &timeout);
	sdio_writeb(&m->function, 0xc3, 0x100, &retry);
	sdio_release_host(&m->function);
	KUNIT_EXPECT_EQ(test, timeout, -ETIMEDOUT); KUNIT_EXPECT_EQ(test, retry, 0);
	KUNIT_EXPECT_EQ(test, m->card_memory[0x100], (u8)0xc3); KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void function_interrupt(struct sdio_func *func) { m->function_irqs++; }
static void fixed_address_cmd53_keeps_mailbox_address(struct kunit *test)
{
	dma_mode = true;
	KUNIT_ASSERT_EQ(test, setup_host(test), 0);
	u8 *buf = kunit_kmalloc(test, 512, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, buf);
	for (unsigned int i = 0; i < 512; i++) buf[i] = (i * 13) & 255;
	u8 last = buf[511];
	m->card_memory[0x12001] = 0xa7;
	sdio_claim_host(&m->function);
	int tx = sdio_writesb(&m->function, 0x12000, buf, 512);
	memset(buf, 0, 512);
	int rx = sdio_readsb(&m->function, buf, 0x12000, 512);
	sdio_release_host(&m->function);
	KUNIT_EXPECT_EQ(test, tx, 0); KUNIT_EXPECT_EQ(test, rx, 0);
	for (unsigned int i = 0; i < 512; i++) KUNIT_EXPECT_EQ(test, buf[i], last);
	KUNIT_EXPECT_EQ(test, m->card_memory[0x12000], last);
	KUNIT_EXPECT_EQ(test, m->card_memory[0x12001], (u8)0xa7);
	KUNIT_EXPECT_EQ(test, m->dma_commands, 2U); KUNIT_EXPECT_FALSE(test, m->increment);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static void sdio_function_irq_masks_rearms_and_preserves_clock(struct kunit *test)
{
	dma_mode = true;
	KUNIT_ASSERT_EQ(test, setup_host(test), 0);
	struct mmc_host *mmc = controller_mmc();
	sdio_claim_host(&m->function);
	int claim = sdio_claim_irq(&m->function, function_interrupt);
	sdio_release_host(&m->function);
	KUNIT_ASSERT_EQ(test, claim, 0);
	KUNIT_EXPECT_TRUE(test, m->regs[SDMMC_INTMASK / 4] & BIT(16));
	KUNIT_EXPECT_FALSE(test, m->regs[SDMMC_CLKENA / 4] & SDMMC_CLKEN_LOW_PWR);
	for (unsigned int i = 0; i < 2; i++) {
		raise_irq(BIT(16), 0);
		flush_work(&mmc->sdio_irq_work);
		KUNIT_EXPECT_EQ(test, m->function_irqs, i + 1);
		KUNIT_EXPECT_TRUE(test, m->regs[SDMMC_INTMASK / 4] & BIT(16));
	}
	sdio_claim_host(&m->function);
	int release = sdio_release_irq(&m->function);
	sdio_release_host(&m->function);
	KUNIT_EXPECT_EQ(test, release, 0);
	KUNIT_EXPECT_FALSE(test, m->regs[SDMMC_INTMASK / 4] & BIT(16));
	KUNIT_EXPECT_TRUE(test, m->regs[SDMMC_CLKENA / 4] & SDMMC_CLKEN_LOW_PWR);
	KUNIT_EXPECT_FALSE(test, m->invalid);
}
static struct kunit_case cases[] = {
	KUNIT_CASE(real_probe_and_cmd52), KUNIT_CASE(pio_short_and_odd_cmd53_roundtrips),
	KUNIT_CASE(idmac_multiblock_scatter_roundtrip), KUNIT_CASE(dma_alignment_fallback_and_crc_recovery),
	KUNIT_CASE(command_timeout_returns_error_and_next_cmd52_works),
	KUNIT_CASE(fixed_address_cmd53_keeps_mailbox_address),
	KUNIT_CASE(sdio_function_irq_masks_rearms_and_preserves_clock), {}};
static struct kunit_suite suite = {.name = "cnc1800l-sdio-host", .test_cases = cases};
kunit_test_suite(suite);
MODULE_LICENSE("GPL");
