// SPDX-License-Identifier: GPL-2.0-only
/* CNC1800L-specific initialization from the Cavium DSM232 MSHCI driver.
 * The register block/IDMAC/SDIO interrupt layout matches upstream dw_mmc.
 * GPIO reset/power sequencing is provided by mmc-pwrseq-simple in DT.
 */
#include <linux/delay.h>
#include <linux/mfd/syscon.h>
#include <linux/mmc/host.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include "dw_mmc.h"
#include "dw_mmc-pltfm.h"

/* CNC extension, not the 64-bit IDMAC descriptor-address register. */
#define CNC_CLKSEL 0x9c

static int cnc_dw_init(struct dw_mci *host)
{
	struct device_node *np = host->dev->of_node;
	struct regmap *clocks, *pinmux;
	int ret;

	clocks = syscon_regmap_lookup_by_phandle(np, "celestial,clock-syscon");
	if (IS_ERR(clocks))
		return PTR_ERR(clocks);
	pinmux = syscon_regmap_lookup_by_phandle(np, "celestial,pinmux-syscon");
	if (IS_ERR(pinmux))
		return PTR_ERR(pinmux);
	/* Preserve the exact vendor 0xb2100140 initialization. A narrower SDIO
	 * gate mask is not documented by this SDK and must not be guessed.
	 */
	ret = regmap_write(clocks, 0x140, 0xffffffff);
	if (ret)
		return ret;
	ret = regmap_update_bits(pinmux, 0x24, BIT(0), BIT(0));
	if (ret)
		return ret;
	msleep(100);
	/* SDK command words never request the optional HOLD-register path.
	 * Keep its setting for both ordinary commands and SDIO aborts.
	 */
	set_bit(DW_MMC_CARD_NO_USE_HOLD, &host->flags);
	return 0;
}

static void cnc_dw_set_ios(struct dw_mci *host, struct mmc_ios *ios)
{
	u32 phase = 0x00010001;

	/* The SDK's mshci_set_ios programs both sample/drive selectors for
	 * every bus-width change, including 1-bit card identification. Generic
	 * dw_mmc only handles CTYPE/UHS_REG; leaving CLKSEL at reset is unsafe.
	 * The legacy DDR bus-width values became timing modes in current MMC.
	 */
	if (ios->timing == MMC_TIMING_MMC_DDR52 ||
	    ios->timing == MMC_TIMING_UHS_DDR50)
		phase = 0x00020002;
	writel(phase, host->regs + CNC_CLKSEL);
}

static const struct dw_mci_drv_data cnc_dw_data = {
	.init = cnc_dw_init,
	.set_ios = cnc_dw_set_ios,
};

static int cnc_dw_probe(struct platform_device *pdev)
{
	return dw_mci_pltfm_register(pdev, &cnc_dw_data);
}

static const struct of_device_id cnc_dw_match[] = {
	{ .compatible = "celestial,cnc1800l-mshc" },
	{ }
};
MODULE_DEVICE_TABLE(of, cnc_dw_match);
static struct platform_driver cnc_dw_driver = {
	.probe = cnc_dw_probe,
	.remove = dw_mci_pltfm_remove,
	.driver = {
		.name = "cnc1800l-mshc",
		.of_match_table = cnc_dw_match,
		.pm = &dw_mci_pmops,
	},
};
module_platform_driver(cnc_dw_driver);
MODULE_LICENSE("GPL");
