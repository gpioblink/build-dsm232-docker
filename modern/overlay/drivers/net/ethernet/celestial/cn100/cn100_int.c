// SPDX-License-Identifier: GPL-2.0-only
#include <linux/etherdevice.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mii.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include "cn100_default.h"
#include "cn100.h"
#include "cn100_mem.h"
#include "cn100_hw.h"
#include "cn100_int.h"

irqreturn_t cn100_interrupt(int irq, void *data)
{
	struct net_device *ndev = data;
	struct board_info *db = netdev_priv(ndev);
	u32 status;

	spin_lock(&db->lock);
	status = read_reg32(db->io_addr, ETH_INT_REG_ADDR) & ETH_INT_ALL;
	if (!status) {
		spin_unlock(&db->lock);
		return IRQ_NONE;
	}
	if (READ_ONCE(db->stopping)) {
		write_reg32(db->io_addr, ETH_INT_ENB_ADDR, 0);
		write_reg32(db->io_addr, ETH_INT_CLS_ADDR, status);
		spin_unlock(&db->lock);
		return IRQ_HANDLED;
	}
	if ((status & ETH_INT_RX) && napi_schedule_prep(&db->napi)) {
		write_reg32(db->io_addr, ETH_INT_ENB_ADDR, ETH_INT_TX);
		__napi_schedule(&db->napi);
	}
	if (status & ETH_INT_TX) {
		write_reg32(db->io_addr, ETH_INT_CLS_ADDR, ETH_INT_TX);
		if (db->tx_pkt_cnt) {
			db->tx_pkt_cnt--;
			db->stats.tx_packets++;
			netif_wake_queue(ndev);
		}
	}
	spin_unlock(&db->lock);
	return IRQ_HANDLED;
}

static int cn100_receive(struct net_device *ndev, int budget)
{
	struct board_info *db = netdev_priv(ndev);
	u32 ptr = read_reg32(db->io_addr, ETH_RX_RD_ADDR);
	int received = 0;

	while (!READ_ONCE(db->stopping) && received < budget && !(ptr & ETH_FIFO_EMPTY)) {
		unsigned int index = ptr & 0x3fffffff;
		void __iomem *packet;
		struct sk_buff *skb;
		u32 size;

		/* Validate device-provided indices before dereferencing the ring. */
		if (index >= db->rx_buffer.buffer_num) {
			db->stats.rx_errors++;
			write_reg32(db->io_addr, ETH_RX_RD_ADDR,
				    read_reg32(db->io_addr, ETH_RX_WR_ADDR));
			write_reg32(db->io_addr, ETH_INT_CLS_ADDR, ETH_INT_RX);
			break;
		}
		packet = (void __iomem *)db->rx_buffer.rx_buffer_addr[index];
		rmb();
		size = ioread32be(packet + 4);
		if (size < ETH_HLEN || size > RX_BUFFER_ITEM_SIZE - 8) {
			db->stats.rx_length_errors++;
			db->stats.rx_errors++;
			goto next;
		}
		skb = napi_alloc_skb(&db->napi, size + NET_IP_ALIGN);
		if (!skb) {
			db->stats.rx_dropped++;
			goto next;
		}
		skb_reserve(skb, NET_IP_ALIGN);
		memcpy_fromio(skb_put(skb, size), packet + 8, size);
		skb->protocol = eth_type_trans(skb, ndev);
		db->stats.rx_bytes += size;
		db->stats.rx_packets++;
		netif_receive_skb(skb);
next:
		received++;
		write_reg32(db->io_addr, ETH_INT_CLS_ADDR, ETH_INT_RX);
		if ((++ptr & 0x3fffffff) == db->rx_buffer.buffer_num)
			ptr = ~ptr & ETH_FIFO_TOG;
		write_reg32(db->io_addr, ETH_RX_RD_ADDR, ptr);
		ptr = read_reg32(db->io_addr, ETH_RX_RD_ADDR);
	}
	return received;
}

int cn100_poll(struct napi_struct *napi, int budget)
{
	struct board_info *db = container_of(napi, struct board_info, napi);
	int done = cn100_receive(db->ndev, budget);
	unsigned long flags;

	/* NAPI returns the work count; the old driver's boolean return could
	 * strand RX polling or re-enable interrupts before draining the ring.
	 */
	if (done < budget && napi_complete_done(napi, done)) {
		spin_lock_irqsave(&db->lock, flags);
		if (!READ_ONCE(db->stopping))
			write_reg32(db->io_addr, ETH_INT_ENB_ADDR, ETH_INT_ALL);
		spin_unlock_irqrestore(&db->lock, flags);
	}
	return done;
}

netdev_tx_t cn100_start_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct board_info *db = netdev_priv(ndev);
	unsigned long flags;

	if (skb->len > TX_BUFFER_DATA_LEN || skb_linearize(skb)) {
		db->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	if (skb_put_padto(skb, ETH_ZLEN)) {
		db->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}
	spin_lock_irqsave(&db->lock, flags);
	if (db->tx_pkt_cnt || READ_ONCE(db->stopping)) {
		netif_stop_queue(ndev);
		spin_unlock_irqrestore(&db->lock, flags);
		return NETDEV_TX_BUSY;
	}
	netif_stop_queue(ndev);
	memcpy_toio((void __iomem *)db->tx_buffer_t.vir_address, skb->data, skb->len);
	WRITE_ONCE(db->tx_buffer->buffer_len, cpu_to_be32(skb->len));
	db->stats.tx_bytes += skb->len;
	db->tx_pkt_cnt++;
	/* The controller must see payload and big-endian descriptor before DMA. */
	wmb();
	set_tx_buffer(db);
	netif_trans_update(ndev);
	spin_unlock_irqrestore(&db->lock, flags);
	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}
