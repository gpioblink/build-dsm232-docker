/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared test vectors/orchestration, independent of either DMA implementation. */
enum dma_operation { DMA_INIT_ONLY, DMA_LIST_ONE, DMA_LIST_PAIR,
	DMA_LIST_SUBMIT, DMA_LIST_AUTO, DMA_LIST_BUSY, DMA_DIRECT };
struct dma_scenario {
	u32 operation, channel, packet, bytes, units, unit_size, wp, rp;
};
static const struct dma_scenario dma_scenarios[] = {
	{ DMA_INIT_ONLY },
	{ DMA_LIST_ONE, 0, 188, 188 },
	{ DMA_LIST_ONE, 1, 188, 1880 },
	{ DMA_LIST_PAIR, 0, 188, 376 },
	{ DMA_LIST_SUBMIT, 0, 188, 188 },
	{ DMA_LIST_SUBMIT, 1, 188, 188 },
	{ DMA_LIST_AUTO, 0, 188, 188 },
	{ DMA_LIST_BUSY, 1, 188, 188 },
	{ DMA_DIRECT, 0, 188, 940, 256, 512, 0, 0 },
	{ DMA_DIRECT, 1, 188, 940, 256, 512, 0, 0 },
	{ DMA_DIRECT, 0, 192, 960, 256, 512, 0, 0 },
	{ DMA_DIRECT, 1, 204, 1020, 256, 512, 0, 0 },
	{ DMA_DIRECT, 0, 188, 940, 256, 512, 255, 0 },
	{ DMA_DIRECT, 1, 188, 940, 256, 512, 0x80000000, 0 },
	{ DMA_DIRECT, 0, 204, 1020, 256, 512, 0x80000000, 255 },
	{ DMA_DIRECT, 1, 188, 940, 16, 256, 0, 0 },
	{ DMA_DIRECT, 0, 192, 960, 16, 512, 15, 0 },
	{ DMA_DIRECT, 1, 204, 1020, 16, 1024, 0, 0 },
	{ DMA_DIRECT, 0, 188, 376, 256, 512, 0, 0 },
};
#define DMA_SNAPSHOT_BYTES (MIPS_EXTERNAL_BASE_ADDR - XPORT_MEM_BASE)
#define DMA_ORACLE_WORDS 20
#define DMA_ORACLE_MAGIC 0x434e4344

static int run_dma_scenario(const struct dma_scenario *scenario, const char __user *payload)
{
	unsigned int i;
	int ret = 0;

	if (scenario->operation == DMA_INIT_ONLY)
		return 0;
	if (scenario->operation == DMA_DIRECT) {
		xport_writel(IN_CHL_CFG_ADDR(scenario->channel), (3U << 29) |
			(scenario->units << 8) | (scenario->unit_size >> 3));
		xport_writel(IN_CHL_BASE_ADDR(scenario->channel), IN_CHL_BASE_DEF(scenario->channel) >> 3);
		xport_writel(XPORT_CHL_DMA_WP_ADDR(scenario->channel), scenario->wp);
		xport_writel(IN_CHL_RP_ADDR(scenario->channel), scenario->rp);
		return xport_dma_direct_write(payload, scenario->bytes, scenario->channel, scenario->packet);
	}
	if (scenario->operation == DMA_LIST_PAIR) {
		ret = xport_dma_write(payload, scenario->packet, scenario->channel, scenario->packet);
		if (ret < 0)
			return ret;
	}
	if (scenario->operation >= DMA_LIST_SUBMIT) {
		for (i = 0; i < DMA0_MAX_BLOCK_NUM; i++) {
			ret = xport_dma_write(payload, scenario->bytes, scenario->channel, scenario->packet);
			if (ret < 0)
				return ret;
		}
		if (scenario->operation == DMA_LIST_SUBMIT)
			return xport_dma_set(scenario->channel);
		ret = xport_dma_write(payload, scenario->bytes, scenario->channel, scenario->packet);
		if (scenario->operation == DMA_LIST_AUTO)
			return ret;
		for (i = 1; i < DMA0_MAX_BLOCK_NUM; i++) {
			ret = xport_dma_write(payload, scenario->bytes, scenario->channel, scenario->packet);
			if (ret < 0)
				return ret;
		}
	}
	return xport_dma_write(payload, scenario->bytes, scenario->channel, scenario->packet);
}
