// SPDX-License-Identifier: GPL-2.0-only
/* Cavium CN100 platform/network API port. Hardware/DMA algorithms are retained
 * in cn100_hw.c and cn100_mem.c. Only an explicit DT node can activate this
 * optional MAC; it was disabled by the original DSM232 configuration.
 */
#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/ethtool.h>
#include <linux/interrupt.h>
#include <linux/mfd/syscon.h>
#include <linux/mii.h>
#include <linux/module.h>
#include <linux/of_net.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include <linux/workqueue.h>
#include "cn100_default.h"
#include "cn100.h"
#include "cn100_hw.h"
#include "cn100_mem.h"
#include "cn100_phy.h"
#include "cn100_hash.h"
#include "cn100_time.h"
#include "cn100_int.h"

static int cn100_open(struct net_device *ndev);
static int cn100_close(struct net_device *ndev);

static void cn100_reset_work(struct work_struct *work)
{
	struct board_info *db = container_of(work, struct board_info, reset_work);
	struct net_device *ndev = db->ndev;

	/* Reset in process context, serialized with ndo_stop/unregister. */
	rtnl_lock();
	if (netif_running(ndev)) {
		db->reset_counter++;
		db->reset_tx_timeout++;
		db->stats.tx_errors++;
		cn100_close(ndev);
		if (cn100_open(ndev)) {
			netif_carrier_off(ndev);
			netdev_err(ndev, "failed to restart after TX timeout\n");
		}
	}
	rtnl_unlock();
}

static int cn100_mii_ioctl(struct net_device *ndev, struct ifreq *ifr, int cmd)
{
	struct board_info *db = netdev_priv(ndev);
	unsigned long flags;
	int ret;

	if (!netif_running(ndev) || !db->opened)
		return -EINVAL;
	spin_lock_irqsave(&db->lock, flags);
	ret = generic_mii_ioctl(&db->mii, if_mii(ifr), cmd, NULL);
	spin_unlock_irqrestore(&db->lock, flags);
	return ret;
}

static void cn100_drvinfo(struct net_device *ndev, struct ethtool_drvinfo *info)
{
	strscpy(info->driver, "cn100", sizeof(info->driver));
	strscpy(info->version, "1.6-forward-port", sizeof(info->version));
	strscpy(info->bus_info, "platform", sizeof(info->bus_info));
}

static int cn100_get_link(struct net_device *ndev, struct ethtool_link_ksettings *cmd)
{
	struct board_info *db = netdev_priv(ndev);
	unsigned long flags;

	spin_lock_irqsave(&db->lock, flags);
	mii_ethtool_get_link_ksettings(&db->mii, cmd);
	spin_unlock_irqrestore(&db->lock, flags);
	return 0;
}

static int cn100_set_link(struct net_device *ndev, const struct ethtool_link_ksettings *cmd)
{
	struct board_info *db = netdev_priv(ndev);
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&db->lock, flags);
	ret = mii_ethtool_set_link_ksettings(&db->mii, cmd);
	spin_unlock_irqrestore(&db->lock, flags);
	return ret;
}

static int cn100_nway_reset(struct net_device *ndev)
{
	struct board_info *db = netdev_priv(ndev);
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&db->lock, flags);
	ret = mii_nway_restart(&db->mii);
	spin_unlock_irqrestore(&db->lock, flags);
	return ret;
}

static const struct ethtool_ops cn100_ethtool_ops = {
	.get_drvinfo = cn100_drvinfo,
	.get_link_ksettings = cn100_get_link,
	.set_link_ksettings = cn100_set_link,
	.nway_reset = cn100_nway_reset,
	.get_link = ethtool_op_get_link,
};

static int cn100_set_mac(struct net_device *ndev, void *address)
{
	struct board_info *db = netdev_priv(ndev);
	struct sockaddr *addr = address;
	unsigned long flags;
	int ret;

	if (!is_valid_ether_addr(addr->sa_data))
		return -EADDRNOTAVAIL;
	spin_lock_irqsave(&db->lock, flags);
	ret = set_mac_addr(ndev, addr->sa_data);
	spin_unlock_irqrestore(&db->lock, flags);
	return ret;
}

static struct net_device_stats *cn100_get_stats(struct net_device *ndev)
{
	struct board_info *db = netdev_priv(ndev);

	return &db->stats;
}

static const struct net_device_ops cn100_netdev_ops = {
	.ndo_open = cn100_open,
	.ndo_stop = cn100_close,
	.ndo_start_xmit = cn100_start_xmit,
	.ndo_tx_timeout = cn100_timeout,
	.ndo_set_rx_mode = cn100_hash_table,
	.ndo_eth_ioctl = cn100_mii_ioctl,
	.ndo_get_stats = cn100_get_stats,
	.ndo_validate_addr = eth_validate_addr,
	.ndo_set_mac_address = cn100_set_mac,
};

static int cn100_open(struct net_device *ndev)
{
	struct board_info *db = netdev_priv(ndev);
	int ret, i;

	ret = alloc_eth_mem(db);
	if (ret)
		return ret;
	WRITE_ONCE(db->stopping, false);
	napi_enable(&db->napi);
	/* Mask a possibly running bootloader controller before requesting IRQ. */
	write_reg32(db->io_addr, ETH_INT_ENB_ADDR, 0);
	ret = request_irq(ndev->irq, cn100_interrupt, 0, ndev->name, ndev);
	if (ret)
		goto disable_napi;
	ret = init_eth_hw(ndev, db);
	if (ret)
		goto stop_hw;
	ret = set_mac_addr(ndev, ndev->dev_addr);
	if (ret)
		goto stop_hw;
	set_hw_clock(db);
	db->mii.phy_id = -1;
	for (i = 0; i < 32; i++) {
		ret = cn100_phy_read(ndev, i, MII_BMSR);
		if (ret > 0 && ret != 0xffff) {
			db->mii.phy_id = i;
			break;
		}
	}
	if (db->mii.phy_id < 0) {
		ret = -ENODEV;
		goto stop_hw;
	}
	mii_check_media(&db->mii, 1, 1);
	ret = init_eth_timer(ndev);
	if (ret)
		goto stop_hw;
	netif_trans_update(ndev);
	db->opened = true;
	netif_start_queue(ndev);
	return 0;
stop_hw:
	WRITE_ONCE(db->stopping, true);
	release_eth_hw(ndev, db);
	free_irq(ndev->irq, ndev);
disable_napi:
	WRITE_ONCE(db->stopping, true);
	napi_disable(&db->napi);
	release_eth_mem(db);
	return ret;
}

static int cn100_close(struct net_device *ndev)
{
	struct board_info *db = netdev_priv(ndev);

	if (!db->opened)
		return 0;
	db->opened = false;

	netif_stop_queue(ndev);
	WRITE_ONCE(db->stopping, true);
	release_eth_timer(db);
	release_eth_hw(ndev, db);
	free_irq(ndev->irq, ndev);
	napi_disable(&db->napi);
	release_eth_mem(db);
	netif_carrier_off(ndev);
	return 0;
}

static int cn100_platform_probe(struct platform_device *pdev)
{
	struct net_device *ndev;
	struct board_info *db;
	struct regmap *clocks, *pinmux;
	struct resource *resource;
	void __iomem *registers;
	int irq, ret;

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	registers = devm_platform_get_and_ioremap_resource(pdev, 0, &resource);
	if (IS_ERR(registers))
		return PTR_ERR(registers);
	if (resource->start != CN100_BASEADDRESS + 0x800 || resource_size(resource) < 0x2a4)
		return -EINVAL;
	clocks = syscon_regmap_lookup_by_phandle(pdev->dev.of_node, "celestial,clock-syscon");
	if (IS_ERR(clocks))
		return PTR_ERR(clocks);
	pinmux = syscon_regmap_lookup_by_phandle(pdev->dev.of_node, "celestial,pinmux-syscon");
	if (IS_ERR(pinmux))
		return PTR_ERR(pinmux);
	ret = regmap_update_bits(pinmux, 0x20, 1, 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(clocks, 0x200, BIT(2), 0);
	if (ret)
		return ret;
	udelay(100);
	ret = regmap_update_bits(clocks, 0x200, BIT(2), BIT(2));
	if (ret)
		return ret;
	ndev = alloc_etherdev(sizeof(*db));
	if (!ndev)
		return -ENOMEM;
	SET_NETDEV_DEV(ndev, &pdev->dev);
	ndev->irq = irq;
	ndev->netdev_ops = &cn100_netdev_ops;
	ndev->ethtool_ops = &cn100_ethtool_ops;
	ndev->watchdog_timeo = msecs_to_jiffies(5000);
	ndev->min_mtu = ETH_MIN_MTU;
	ndev->max_mtu = ETH_DATA_LEN;
	db = netdev_priv(ndev);
	db->ndev = ndev;
	/* CN100 occupies offsets 0x800..0xaff of the shared media block. */
	db->io_addr = (u32)registers - 0x800;
	spin_lock_init(&db->lock);
	spin_lock_init(&db->rx_lock);
	INIT_WORK(&db->reset_work, cn100_reset_work);
	db->mii = (struct mii_if_info){ .phy_id_mask = 0x1f, .reg_num_mask = 0x1f,
		.full_duplex = 1, .dev = ndev, .mdio_read = cn100_phy_read,
		.mdio_write = cn100_phy_write };
	ret = of_get_ethdev_address(pdev->dev.of_node, ndev);
	if (ret == -EPROBE_DEFER)
		goto free_netdev;
	if (ret)
		eth_hw_addr_random(ndev);
	ret = init_eth_mem(db);
	if (ret)
		goto free_netdev;
	netif_napi_add(ndev, &db->napi, cn100_poll);
	netif_carrier_off(ndev);
	ret = register_netdev(ndev);
	if (ret)
		goto release_mem;
	platform_set_drvdata(pdev, ndev);
	return 0;
release_mem:
	netif_napi_del(&db->napi);
	uninit_eth_mem(db);
free_netdev:
	free_netdev(ndev);
	return ret;
}

static void cn100_platform_remove(struct platform_device *pdev)
{
	struct net_device *ndev = platform_get_drvdata(pdev);
	struct board_info *db = netdev_priv(ndev);

	unregister_netdev(ndev);
	cancel_work_sync(&db->reset_work);
	netif_napi_del(&db->napi);
	uninit_eth_mem(db);
	free_netdev(ndev);
}

static const struct of_device_id cn100_match[] = {
	{ .compatible = "celestial,cnc1800l-ethernet" },
	{ }
};
MODULE_DEVICE_TABLE(of, cn100_match);
static struct platform_driver cn100_driver = {
	.probe = cn100_platform_probe,
	.remove = cn100_platform_remove,
	.driver = { .name = "cn100", .of_match_table = cn100_match },
};
module_platform_driver(cn100_driver);
MODULE_AUTHOR("Celestialsemi");
MODULE_DESCRIPTION("Celestial CN100 MAC current-kernel port");
MODULE_LICENSE("GPL");
