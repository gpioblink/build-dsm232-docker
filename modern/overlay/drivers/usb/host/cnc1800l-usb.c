// SPDX-License-Identifier: GPL-2.0-only
/* CNC1800L USB reset/ULPI setup, from Cavium's EHCI and OHCI glue.
 * The two host controllers share reset and PHY registers. Reset once before
 * creating either child, rather than disrupting an already running companion.
 * Transfer scheduling and DMA are handled by the current upstream HCDs.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_irq.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/usb.h>
#include <linux/usb/hcd.h>
#include <linux/usb/ehci_pdriver.h>

#define CNC_SOFT_RESET	0x200
#define CNC_ULPI_BYPASS	0x218
#define CNC_USB_RESET	BIT(4)

static int cnc_ehci_pre_setup(struct usb_hcd *hcd)
{
	u32 mode = readl(hcd->regs + 0x110);

	/* Original make_hc: only device/host states 0 and 3 are sane. */
	if ((mode & 3) != 0 && (mode & 3) != 3)
		return -EIO;
	writel(mode | 3, hcd->regs + 0x110);
	return 0;
}

static struct usb_ehci_pdata cnc_ehci_data = {
	.caps_offset = 0x100,
	.pre_setup = cnc_ehci_pre_setup,
};

static bool cnc_usb_is_hci(struct device_node *node)
{
	return of_device_is_compatible(node, "generic-ehci") ||
	       of_device_is_compatible(node, "generic-ohci");
}

/* of_platform_populate's auxdata is borrowed, but platform_device_release
 * frees platform_data. Create these two children explicitly so each EHCI
 * receives an owned copy before driver binding; all failures are reported.
 */
static int cnc_usb_populate(struct platform_device *pdev)
{
	of_node_set_flag(pdev->dev.of_node, OF_POPULATED_BUS);
	for_each_available_child_of_node_scoped(pdev->dev.of_node, node) {
		struct platform_device *child;
		int ret;

		if (!cnc_usb_is_hci(node))
			continue;
		if (of_node_test_and_set_flag(node, OF_POPULATED))
			return -EBUSY;
		child = of_device_alloc(node, NULL, &pdev->dev);
		if (!child) {
			of_node_clear_flag(node, OF_POPULATED);
			return -ENOMEM;
		}
		if (of_device_is_compatible(node, "generic-ehci")) {
			ret = platform_device_add_data(child, &cnc_ehci_data,
						      sizeof(cnc_ehci_data));
			if (ret)
				goto put_child;
		}
		/* Match the OF platform helper's DMA and MSI setup. */
		child->dev.coherent_dma_mask = DMA_BIT_MASK(32);
		if (!child->dev.dma_mask)
			child->dev.dma_mask = &child->dev.coherent_dma_mask;
		child->dev.bus = &platform_bus_type;
		of_msi_configure(&child->dev, node);
		ret = of_device_add(child);
		if (ret)
			goto put_child;
		continue;
put_child:
		platform_device_put(child);
		of_node_clear_flag(node, OF_POPULATED);
		return ret;
	}
	return 0;
}

static int cnc_usb_check_children(struct platform_device *pdev, bool populated)
{
	unsigned int count = 0;

	for_each_available_child_of_node_scoped(pdev->dev.of_node, node) {
		struct platform_device *child;
		int ret;

		if (!cnc_usb_is_hci(node))
			continue;
		count++;
		child = of_find_device_by_node(node);
		if (!child) {
			if (populated)
				return -ENODEV;
			continue;
		}
		/* Never reset a controller which is already represented by a
		 * live platform device, including one owned by another parent.
		 * After population only registration is required: child driver
		 * binding may legitimately be deferred.
		 */
		ret = populated && child->dev.parent == &pdev->dev ? 0 : -EBUSY;
		platform_device_put(child);
		if (ret)
			return ret;
	}
	return count ? 0 : -ENODEV;
}

static int cnc_usb_probe(struct platform_device *pdev)
{
	struct regmap *map;
	unsigned int saved_reset, saved_bypass;
	bool bypass_attempted = false;
	int ret, restore;

	if (usb_disabled())
		return -ENODEV;
	ret = cnc_usb_check_children(pdev, false);
	if (ret)
		return ret;
	map = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
					     "celestial,clock-syscon");
	if (IS_ERR(map))
		return PTR_ERR(map);
	ret = regmap_read(map, CNC_SOFT_RESET, &saved_reset);
	if (ret)
		return ret;
	ret = regmap_read(map, CNC_ULPI_BYPASS, &saved_bypass);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, CNC_SOFT_RESET, CNC_USB_RESET, 0);
	if (ret)
		goto rollback;
	udelay(100);
	ret = regmap_update_bits(map, CNC_SOFT_RESET, CNC_USB_RESET,
				 CNC_USB_RESET);
	if (ret)
		goto rollback;
	/* Matches both original host drivers: USB0/USB1 ULPI bypass enabled. */
	bypass_attempted = true;
	ret = regmap_update_bits(map, CNC_ULPI_BYPASS, 3, 3);
	if (ret)
		goto rollback;
	udelay(100);
	ret = cnc_usb_populate(pdev);
	if (!ret)
		/* Require every enabled host to be registered before publication. */
		ret = cnc_usb_check_children(pdev, true);
	if (ret)
		of_platform_depopulate(&pdev->dev);
	else {
		platform_set_drvdata(pdev, map);
		return 0;
	}
rollback:
	/* Children must be removed before shared reset/PHY state changes.
	 * Restore only our bits, preserving unrelated concurrent syscon users.
	 * A failed write may have taken effect, so also roll that write back.
	 */
	if (bypass_attempted) {
		restore = regmap_update_bits(map, CNC_ULPI_BYPASS, 3, saved_bypass & 3);
		if (restore)
			dev_err(&pdev->dev, "USB bypass rollback failed: %d\n", restore);
	}
	restore = regmap_update_bits(map, CNC_SOFT_RESET, CNC_USB_RESET,
				     saved_reset & CNC_USB_RESET);
	if (restore)
		dev_err(&pdev->dev, "USB reset rollback failed: %d\n", restore);
	return ret;
}

static void cnc_usb_remove(struct platform_device *pdev)
{
	struct regmap *map = platform_get_drvdata(pdev);
	int ret;

	of_platform_depopulate(&pdev->dev);
	/* The SDK helper named bypassdisable ORs bit 0; it does not clear
	 * bit 1. Preserve that actual sequence rather than guessing from its
	 * name which PHY/clock bits can be disabled.
	 */
	if (map) {
		ret = regmap_update_bits(map, CNC_ULPI_BYPASS, BIT(0), BIT(0));
		if (ret)
			dev_err(&pdev->dev, "USB bypass stop update failed: %d\n", ret);
	}
	platform_set_drvdata(pdev, NULL);
}

static const struct of_device_id cnc_usb_match[] = {
	{ .compatible = "celestial,cnc1800l-usb-host" },
	{ }
};
MODULE_DEVICE_TABLE(of, cnc_usb_match);
static struct platform_driver cnc_usb_driver = {
	.probe = cnc_usb_probe,
	.remove = cnc_usb_remove,
	.driver = {
		.name = "cnc1800l-usb-host",
		.of_match_table = cnc_usb_match,
	},
};
module_platform_driver(cnc_usb_driver);
MODULE_LICENSE("GPL");
