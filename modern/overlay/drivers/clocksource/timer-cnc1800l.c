// SPDX-License-Identifier: GPL-2.0-only
/*
 * Experimental CNC1800L timer port from the DSM232 GPL BSP's
 * arch/arm/mach-celestial/cnc1800l_time.c.
 * Original author: Xiaodong Fan <xiaodong.fan@caviumnetworks.com>, 2011.
 * Register accesses and frequencies are preserved; the clock-event API is new.
 * No hardware validation has been performed.
 */
#include <linux/clk.h>
#include <linux/clockchips.h>
#include <linux/clocksource.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/sched_clock.h>

#define PRELOAD 0x00
#define THRESHOLD 0x08
#define MODE 0x10
#define IRQ_ENABLE 0x14
#define IRQ_CLEAR 0x18
#define ENABLE 0x1c
#define APB_LOAD 0x00
#define APB_CURRENT 0x04
#define APB_CONTROL 0x08

static void __iomem *event_base;
static void __iomem *source_base;
static unsigned long event_rate;
static bool cnc_timer_registered;

static u64 notrace cnc_read_counter(void)
{
	u32 high, low, high2;

	/* The BSP uses halfword accesses to this APB down-counter. */
	do {
		high = readw_relaxed(source_base + APB_CURRENT + 2);
		low = readw_relaxed(source_base + APB_CURRENT);
		high2 = readw_relaxed(source_base + APB_CURRENT + 2);
	} while (high != high2);
	return (u32)~((high << 16) | low);
}

static u64 cnc_clocksource_read(struct clocksource *cs)
{
	return cnc_read_counter();
}

static struct clocksource cnc_source = {
	.name = "cnc1800l-apb",
	.rating = 250,
	.read = cnc_clocksource_read,
	.mask = CLOCKSOURCE_MASK(32),
	.flags = CLOCK_SOURCE_IS_CONTINUOUS,
};

static void cnc_clear_irq(u32 mask)
{
	writel(mask, event_base + IRQ_CLEAR);
	writel(0, event_base + IRQ_CLEAR);
}

static int cnc_shutdown(struct clock_event_device *dev)
{
	writel(0, event_base + ENABLE);
	writel(0, event_base + IRQ_ENABLE);
	cnc_clear_irq(7);
	return 0;
}

static int cnc_next_event(unsigned long delta, struct clock_event_device *dev)
{
	/* A zero threshold is not a programmable event in the BSP. */
	if (!delta)
		return -ETIME;
	writel(0, event_base + ENABLE);
	cnc_clear_irq(7);
	writel(delta, event_base + THRESHOLD);
	writel(0, event_base + PRELOAD);
	writel(1, event_base + MODE);
	writel(1, event_base + IRQ_ENABLE);
	writel(1, event_base + ENABLE);
	return 0;
}

static int cnc_periodic(struct clock_event_device *dev)
{
	cnc_shutdown(dev);
	writel(DIV_ROUND_CLOSEST(event_rate, HZ), event_base + THRESHOLD);
	writel(0, event_base + PRELOAD);
	writel(0, event_base + MODE);
	writel(1, event_base + IRQ_ENABLE);
	writel(1, event_base + ENABLE);
	return 0;
}

static struct clock_event_device cnc_event = {
	.name = "cnc1800l-ahb",
	.rating = 250,
	.features = CLOCK_EVT_FEAT_ONESHOT | CLOCK_EVT_FEAT_PERIODIC,
	.set_state_shutdown = cnc_shutdown,
	.set_state_oneshot = cnc_shutdown,
	.set_state_periodic = cnc_periodic,
	.set_next_event = cnc_next_event,
};

static irqreturn_t cnc_timer_irq(int irq, void *dev_id)
{
	void (*handler)(struct clock_event_device *) = READ_ONCE(cnc_event.event_handler);

	/* A pending/polled IRQ can arrive between request_irq and clockevent
	 * publication. Acknowledge it without calling an unset handler.
	 */
	cnc_clear_irq(1);
	if (handler)
		handler(&cnc_event);
	return IRQ_HANDLED;
}

static int __init cnc_timer_init(struct device_node *np)
{
	struct clk *event_clk, *source_clk;
	unsigned long source_rate;
	int irq, ret;

	/* The counters and callbacks are global, as on the original board.
	 * Do not replace live mappings if a second DT node is supplied.
	 */
	if (cnc_timer_registered)
		return -EBUSY;
	event_base = of_iomap(np, 0);
	if (!event_base)
		return -ENOMEM;
	source_base = of_iomap(np, 1);
	if (!source_base) {
		ret = -ENOMEM;
		goto unmap_event;
	}
	event_clk = of_clk_get_by_name(np, "event");
	if (IS_ERR(event_clk)) {
		ret = PTR_ERR(event_clk);
		goto unmap_source;
	}
	source_clk = of_clk_get_by_name(np, "source");
	if (IS_ERR(source_clk)) {
		ret = PTR_ERR(source_clk);
		goto put_event;
	}
	ret = clk_prepare_enable(event_clk);
	if (ret)
		goto put_source;
	ret = clk_prepare_enable(source_clk);
	if (ret)
		goto disable_event;
	event_rate = clk_get_rate(event_clk);
	source_rate = clk_get_rate(source_clk);
	if (!event_rate || !source_rate) {
		ret = -EINVAL;
		goto disable_source;
	}
	irq = irq_of_parse_and_map(np, 0);
	if (!irq) {
		ret = -EINVAL;
		goto disable_source;
	}
	cnc_shutdown(&cnc_event);
	ret = request_irq(irq, cnc_timer_irq, IRQF_TIMER | IRQF_IRQPOLL,
			  "cnc1800l-timer", &cnc_event);
	if (ret)
		goto disable_source;

	/* Free-running APB source: enable | user-defined period | IRQ mask. */
	writel(0, source_base + APB_CONTROL);
	writew(0xffff, source_base + APB_LOAD);
	writew(0xffff, source_base + APB_LOAD + 2);
	writel(7, source_base + APB_CONTROL);
	ret = clocksource_register_hz(&cnc_source, source_rate);
	if (ret)
		goto free_interrupt;
	cnc_timer_registered = true;
	sched_clock_register(cnc_read_counter, 32, source_rate);
	cnc_event.irq = irq;
	cnc_event.cpumask = cpumask_of(0);
	clockevents_config_and_register(&cnc_event, event_rate, 15, 0xfffffffc);
	return 0;

free_interrupt:
	/* No registered clocksource/clockevent can use these windows yet. */
	writel(0, source_base + APB_CONTROL);
	cnc_shutdown(&cnc_event);
	free_irq(irq, &cnc_event);
disable_source:
	clk_disable_unprepare(source_clk);
disable_event:
	clk_disable_unprepare(event_clk);
put_source:
	clk_put(source_clk);
put_event:
	clk_put(event_clk);
unmap_source:
	iounmap(source_base);
	source_base = NULL;
unmap_event:
	iounmap(event_base);
	event_base = NULL;
	event_rate = 0;
	return ret;
}
TIMER_OF_DECLARE(cnc1800l, "celestial,cnc1800l-timer", cnc_timer_init);
