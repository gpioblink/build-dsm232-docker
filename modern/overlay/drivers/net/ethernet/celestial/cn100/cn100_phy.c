// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/iopoll.h>
#include <linux/mii.h>
#include <linux/netdevice.h>
#include <linux/workqueue.h>
#include "cn100_default.h"
#include "cn100.h"
#include "cn100_mem.h"
#include "cn100_hw.h"
#include "cn100_phy.h"

static int cn100_mdio_wait(struct board_info *db)
{
	u32 value;

	return readl_poll_timeout_atomic((void __iomem *)(db->io_addr + ETH_MAC_MIND),
					 value, !(value & 1), 2, 10000);
}

int cn100_phy_read(struct net_device *ndev, int phy, int reg)
{
	struct board_info *db = netdev_priv(ndev);
	int ret;

	write_reg32(db->io_addr, ETH_MAC_MADR, (phy << 8) | reg);
	ret = cn100_mdio_wait(db);
	if (ret)
		return ret;
	write_reg32(db->io_addr, ETH_MAC_MCMD, 0);
	write_reg32(db->io_addr, ETH_MAC_MCMD, 1);
	ret = cn100_mdio_wait(db);
	if (ret)
		return ret;
	return read_reg32(db->io_addr, ETH_MAC_MRDD);
}

void cn100_phy_write(struct net_device *ndev, int phy, int reg, int value)
{
	struct board_info *db = netdev_priv(ndev);

	write_reg32(db->io_addr, ETH_MAC_MADR, (phy << 8) | reg);
	if (cn100_mdio_wait(db))
		return;
	write_reg32(db->io_addr, ETH_MAC_MWTD, value);
	if (cn100_mdio_wait(db))
		netdev_warn(ndev, "MDIO write timed out\n");
}
