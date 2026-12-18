// SPDX-License-Identifier: GPL-2.0-only
#include <linux/etherdevice.h>
#include <linux/mii.h>
#include <linux/netdevice.h>
#include <linux/timer.h>
#include <linux/workqueue.h>
#include "cn100_default.h"
#include "cn100.h"
#include "cn100_hw.h"
#include "cn100_mem.h"
#include "cn100_time.h"

static void cn100_timer(struct timer_list *timer)
{
	struct board_info *db = timer_container_of(db, timer, timer);
	unsigned long flags;
	u32 config;

	spin_lock_irqsave(&db->lock, flags);
	mii_check_media(&db->mii, netif_msg_link(db), 0);
	config = read_reg32(db->io_addr, ETH_MAC_CFG1);
	write_reg32(db->io_addr, ETH_MAC_CFG1,
		    db->mii.full_duplex ? config | 1 : config & ~1);
	spin_unlock_irqrestore(&db->lock, flags);
	mod_timer(&db->timer, CN100_TIMER_WUT);
}

void cn100_timeout(struct net_device *ndev, unsigned int txqueue)
{
	struct board_info *db = netdev_priv(ndev);

	schedule_work(&db->reset_work);
}

int init_eth_timer(struct net_device *ndev)
{
	struct board_info *db = netdev_priv(ndev);

	timer_setup(&db->timer, cn100_timer, 0);
	mod_timer(&db->timer, CN100_TIMER_WUT);
	return 0;
}

void release_eth_timer(struct board_info *db)
{
	timer_shutdown_sync(&db->timer);
}
